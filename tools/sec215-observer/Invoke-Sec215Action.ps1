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
    [switch]$DryRun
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
    switch ($Fallback) {
        'click-center' {
            if (Click-Sec215ActionElement $Target 'left') { return 'click-center' }
        }
        'send-return' {
            if (Send-Sec215ActionKeySequence 'Return') { return 'send-return' }
        }
        'send-escape' {
            if (Send-Sec215ActionKeySequence 'Escape') { return 'send-escape' }
        }
        'uia-focus' {
            $id = [string]$Action.success.automationId
            if ($id) {
                $element = Find-Sec215ActionElement $Window @{ kind = 'element'; scope = 'window'; automationId = $id } $Trace
                if ($null -ne $element) { $element.SetFocus(); return 'uia-focus' }
            }
        }
        'click-title' {
            $title = Get-Sec215ActionElementByName $Window '体素数量'
            if ($null -ne $title -and (Click-Sec215ActionElement $title 'left')) { return 'click-title' }
        }
        'click-blank' {
            $handle = Get-Sec215ActionWindowHandle $Window
            $rect = New-Object Sec215ActionNative+RECT
            if ($handle -ne [IntPtr]::Zero -and [Sec215ActionNative]::GetWindowRect($handle, [ref]$rect)) {
                $x = $rect.Right - 30
                $y = $rect.Top + 120
                if ([Sec215ActionNative]::ClickAt($x, $y, $false) -eq 2) { return 'click-blank' }
            }
        }
        'click-expander' {
            if ($null -ne $Target) {
                $r = $Target.Current.BoundingRectangle
                if ($r.Width -gt 0 -and $r.Height -gt 0) {
                    $x = [int]($r.X + 8)
                    $y = [int]($r.Y + ($r.Height / 2))
                    if ([Sec215ActionNative]::ClickAt($x, $y, $false) -eq 2) { return 'click-expander' }
                }
            }
        }
    }
    return $null
}

$startedAt = Get-Sec215UtcNow
$stopwatch = [Diagnostics.Stopwatch]::StartNew()
$statusBefore = Read-Sec215ActionEventStatus -RoundPath $RoundPath
$trace = @{}
$selectorUsed = $null
$fallbackUsed = $null
$inputSent = $false
$success = $false
$stopRequired = $false
$errorText = $null
$screenshotPath = $null
$readback = [ordered]@{}
$context = @{ MenuOpened = $false; MenuItems = @(); MenuUnverified = $false }
$beforeValues = @{}
$window = $null

try {
    $window = Get-Sec215ActionTopWindow -ProcessId $QtPid -ProcessName $QtProcessName -TitleContains $QtWindowTitleContains
    if ($null -eq $window) { throw 'window not found' }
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
        [void](Focus-Sec215ActionWindow $window)
        switch ([string]$action.operation) {
            'activate' {
                $ok = Focus-Sec215ActionWindow $window
                $inputSent = [bool]$ok
                $selectorUsed = 'window-foreground'
                if (-not $ok) { throw 'activate failed' }
            }
            'invoke' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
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
                $target.SetFocus()
                $inputSent = $true
                $readback.mode = 'uia-setfocus'
                $readback.target = Get-Sec215ActionElementSnapshot $target
            }
            'setValue' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $value = Resolve-Sec215ActionPlaceholder ([string]$action.value) $catalog
                $mode = Set-Sec215ActionElementValue $target $value
                if ($mode -ne 'value-pattern') {
                    $target.SetFocus()
                    [void](Send-Sec215ActionKeySequence 'Ctrl+A')
                    if (-not (Send-Sec215ActionText $value)) { throw 'real-key text send failed' }
                    $mode = 'real-keys'
                    $fallbackUsed = 'real-keys'
                }
                $inputSent = $true
                if (-not [string]::IsNullOrWhiteSpace([string]$action.restoreFocusAutomationId)) {
                    $restore = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'page'; scopeAutomationId = [string]$action.target.scopeAutomationId; automationId = [string]$action.restoreFocusAutomationId } $trace
                    if ($null -eq $restore) {
                        $restore = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'window'; automationId = [string]$action.restoreFocusAutomationId } $trace
                    }
                    if ($null -ne $restore) { $restore.SetFocus() }
                }
                $readback.mode = $mode
                $readback.target = Get-Sec215ActionElementSnapshot $target
            }
            'sendKeys' {
                $from = $null
                if (-not [string]::IsNullOrWhiteSpace([string]$action.fromAutomationId)) {
                    $from = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'window'; automationId = [string]$action.fromAutomationId } $trace
                    if ($null -eq $from) { throw ('focus source not found: ' + [string]$action.fromAutomationId) }
                    $from.SetFocus()
                    $selectorUsed = 'automationId:' + [string]$action.fromAutomationId
                }
                $ok = Send-Sec215ActionKeySequence ([string]$action.keys)
                $inputSent = $true
                if (-not $ok) {
                    foreach ($fallback in @($action.fallback)) {
                        $mode = Invoke-Sec215ActionFallback $action $window $from $fallback $trace
                        if ($mode) { $fallbackUsed = $mode; $ok = $true; break }
                    }
                }
                if (-not $ok) { throw ('key send failed: ' + [string]$action.keys) }
                # Keys such as Escape/Tab may need a different delivery path (popup focus, commit
                # on focus-out). Give the primary key a short settle window, then try the catalog
                # fallback once; the outer success wait still uses the full action timeout.
                $quickSuccess = Wait-Sec215ActionCondition {
                    Test-Sec215ActionSuccessCondition -Condition $action.success -Window $window -Catalog $catalog -BeforeValues $beforeValues -Context $context
                } ([Math]::Min(1000, $timeoutMs)) 100
                if (-not $quickSuccess) {
                    foreach ($fallback in @($action.fallback)) {
                        $mode = Invoke-Sec215ActionFallback $action $window $from $fallback $trace
                        if ($mode) { $fallbackUsed = $mode; break }
                    }
                }
                $readback.mode = 'sendinput'
                $readback.keys = [string]$action.keys
                $readback.focused = Get-Sec215ActionFocusedElement
            }
            'toggle' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $mode = Toggle-Sec215ActionElement $target ([bool]$action.ensureChecked)
                if ($mode -ne 'uia-toggle') {
                    if (Click-Sec215ActionElement $target 'left') { $mode = 'click-center'; $fallbackUsed = 'click-center' }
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
                if (-not (Click-Sec215ActionElement $target 'right')) { throw 'right click failed' }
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
if ($statusBefore.available -and $statusAfter.available -and
    $null -ne $statusBefore.newEventsTotal -and $null -ne $statusAfter.newEventsTotal -and
    [int64]$statusAfter.newEventsTotal -gt [int64]$statusBefore.newEventsTotal) {
    $stopRequired = $true
    $success = $false
    if (-not $errorText) { $errorText = 'new event during action' }
    $stopPath = Join-Path $RoundPath 'STOP_NEW_BUSINESS.json'
    Write-Sec215AtomicJson -Path $stopPath -Value ([ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        reason = 'new event during action'
        intentId = $IntentId
        newEventsBefore = $statusBefore.newEventsTotal
        newEventsAfter = $statusAfter.newEventsTotal
    })
}

if (([bool]$action.capture -or -not $success) -and -not [string]::IsNullOrWhiteSpace($ScreenshotDir)) {
    $windowHandle = Get-Sec215ActionWindowHandle $window
    $screenshotPath = Join-Path $ScreenshotDir ($IntentId + '.png')
    $bytes = Save-Sec215ActionScreenshot -Handle $windowHandle -Path $screenshotPath
    if ($null -eq $bytes) { $screenshotPath = $null }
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
    readback = $readback
    eventStatusBefore = $statusBefore
    eventStatusAfter = $statusAfter
    screenshot = $screenshotPath
    error = $errorText
}
Write-Sec215AtomicJson -Path $ResultPath -Value $result
if ($stopRequired) { exit 2 }
if ($success) { exit 0 }
exit 3
