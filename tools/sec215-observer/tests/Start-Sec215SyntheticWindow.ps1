param(
    [Parameter(Mandatory = $true)][string]$ReadyPath,
    [Parameter(Mandatory = $true)][string]$StopPath,
    [string]$Title = 'SEC215 Synthetic Window',
    [switch]$ChildWindow,
    [switch]$TopMost,
    [int64]$RestoreForegroundHwnd = 0,
    [int]$RestoreTargetPid = 0,
    [int]$X = -2147483648,
    [int]$Y = -2147483648,
    [int]$Width = 0,
    [int]$Height = 0,
    [int64]$CopyBoundsFromHwnd = 0
)
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'Sec215.Common.ps1')
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$readyDir = Split-Path -Parent $ReadyPath
if ($readyDir -and -not (Test-Path -LiteralPath $readyDir)) { New-Item -ItemType Directory -Force -Path $readyDir | Out-Null }

if ($ChildWindow -and -not ('Sec215ActivationProbe' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Sec215ActivationProbe
{
    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);
}
'@ -Language CSharp -ErrorAction Stop
}
if ($CopyBoundsFromHwnd -ne 0 -and -not ('Sec215WindowRectQuery' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Sec215WindowRectQuery
{
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
}
'@ -Language CSharp -ErrorAction Stop
}

if ($ChildWindow) {
    # Deterministic activation-refusal fixture: a non-top-level child window cannot become
    # the foreground window. The fixture attempts SetForegroundWindow on it and records the
    # readback so the test can prove the refusal actually happened.
    Add-Type -AssemblyName UIAutomationClient -ErrorAction Stop
    Add-Type -AssemblyName UIAutomationTypes -ErrorAction Stop
    $parent = New-Object System.Windows.Forms.Form
    $parent.Text = 'SEC215-ChildHost'
    $parent.Name = 'sec215ChildHost'
    $parent.Width = 1100
    $parent.Height = 720
    $parent.StartPosition = 'CenterScreen'
    $child = New-Object System.Windows.Forms.Form
    $child.TopLevel = $false
    $child.Text = $Title
    $child.Name = 'sec215ChildTarget'
    $child.Width = 600
    $child.Height = 400
    $child.Location = New-Object System.Drawing.Point(20, 20)
    $parent.Controls.Add($child)
    $childTimer = New-Object System.Windows.Forms.Timer
    $childTimer.Interval = 200
    $childTimer.add_Tick({ if (Test-Path -LiteralPath $StopPath) { $childTimer.Stop(); $parent.Close() } })
    $parent.add_Shown({
        $child.Visible = $true
        $childHandle = [int64]$child.Handle
        $setResult = [bool][Sec215ActivationProbe]::SetForegroundWindow([IntPtr]$childHandle)
        $foreground = [int64][Sec215ActivationProbe]::GetForegroundWindow()
        # The fixture must not keep the foreground from the registered target: the blocked
        # child is intentionally not activatable, so the observe-only guard needs the target
        # already foreground when it starts. The caller is the foreground process here, which
        # is what makes this hand-back deterministic.
        $restoreRequested = ($RestoreForegroundHwnd -gt 0)
        $restoreResult = $false
        $foregroundAfterRestore = $foreground
        if ($restoreRequested) {
            $restoreResult = [bool][Sec215ActivationProbe]::SetForegroundWindow([IntPtr]$RestoreForegroundHwnd)
            $foregroundAfterRestore = [int64][Sec215ActivationProbe]::GetForegroundWindow()
        }
        # Disable the fixture windows only after the refusal evidence is captured: a disabled
        # window must not be activated by the blocked-action focus attempts, so the engine
        # fails closed instead of focusing the child.
        $child.Enabled = $false
        $parent.Enabled = $false
        $targetPid = [int]$RestoreTargetPid
        if ($targetPid -le 0 -and $RestoreForegroundHwnd -gt 0) {
            [uint32]$restorePid = 0
            [void][Sec215ActivationProbe]::GetWindowThreadProcessId([IntPtr]$RestoreForegroundHwnd, [ref]$restorePid)
            $targetPid = [int]$restorePid
        }
        # Cross-input-queue activation is asynchronous: the immediate foregroundAfterRestore
        # read may still be the old host. Wait in a bounded, read-only loop for both the
        # registered foreground HWND and the target-owned UIA focus; never steal focus again.
        $restoreConfirm = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd $RestoreForegroundHwnd -TargetPid $targetPid -TimeoutMs 3000 -PollMs 20 `
            -GetForeground { [int64][Sec215ActivationProbe]::GetForegroundWindow() } `
            -GetFocusedPid { try { $focused = [System.Windows.Automation.AutomationElement]::FocusedElement; if ($null -ne $focused) { return [int]$focused.Current.ProcessId } } catch {}; return 0 } `
            -Pump { [System.Windows.Forms.Application]::DoEvents() }
        $readyError = if ($restoreRequested -and $restoreConfirm.confirmed) { $null } elseif ($restoreRequested -and $restoreConfirm.lateMatch) { 'restore foreground late match after deadline' } elseif ($restoreRequested) { 'restore foreground confirmation timeout' } else { 'restore target not requested' }
        $ready = [ordered]@{
            pid = $PID; hwnd = $childHandle; title = $child.Text; at = [DateTime]::UtcNow.ToString('o')
            childWindow = $true; parentHwnd = [int64]$parent.Handle
            activationAttempted = $true; setForegroundWindowResult = $setResult
            foregroundAfterAttempt = $foreground; activationRefused = ($foreground -ne $childHandle)
            restoreRequested = $restoreRequested; restoreResult = $restoreResult
            foregroundAfterRestore = $foregroundAfterRestore
            restoreTargetPid = $targetPid
            foregroundConfirmed = [bool]$restoreConfirm.confirmed
            foregroundAfterConfirm = [int64]$restoreConfirm.foreground
            focusedPidAfterRestore = if ($null -ne $restoreConfirm.focusedPid) { [int]$restoreConfirm.focusedPid } else { $null }
            restoreWaitMs = [int]$restoreConfirm.waitMs
            restoreTimedOut = [bool]$restoreConfirm.timedOut
            restoreLateMatch = [bool]$restoreConfirm.lateMatch
            restoreDeadlineExceeded = [bool]$restoreConfirm.deadlineExceeded
            restoreReasons = @($restoreConfirm.reasons)
            readyError = $readyError
            childEnabled = [bool]$child.Enabled; parentEnabled = [bool]$parent.Enabled
        }
        [IO.File]::WriteAllText($ReadyPath, ($ready | ConvertTo-Json -Compress), [Text.UTF8Encoding]::new($false))
        $childTimer.Start()
    })
    $parent.add_FormClosed({
        $exit = [ordered]@{ at = [DateTime]::UtcNow.ToString('o'); pid = $PID; childHwnd = [int64]$child.Handle; parentHwnd = [int64]$parent.Handle }
        [IO.File]::WriteAllText((Join-Path (Split-Path -Parent $ReadyPath) 'window-exit.json'), ($exit | ConvertTo-Json -Compress), [Text.UTF8Encoding]::new($false))
    })
    [System.Windows.Forms.Application]::Run($parent)
    exit 0
}

$script:handlerErrorLog = Join-Path (Split-Path -Parent $ReadyPath) 'handler-errors.log'
function Write-HandlerError([string]$Where, $ErrorRecord) {
    try {
        $line = [DateTime]::UtcNow.ToString('o') + ' ' + $Where + ' ' + $ErrorRecord.Exception.ToString() + "`n"
        [IO.File]::AppendAllText($script:handlerErrorLog, $line, [Text.UTF8Encoding]::new($false))
    } catch {}
}

$form = New-Object System.Windows.Forms.Form
$form.Text = $Title
$form.Name = 'sec215Synthetic'
$form.Width = 1100
$form.Height = 720
$form.StartPosition = 'CenterScreen'
if ($TopMost) { $form.TopMost = $true }
if ($CopyBoundsFromHwnd -ne 0) {
    $targetRect = New-Object Sec215WindowRectQuery+RECT
    if ([Sec215WindowRectQuery]::GetWindowRect([IntPtr]$CopyBoundsFromHwnd, [ref]$targetRect)) {
        $form.StartPosition = 'Manual'
        $form.Location = New-Object System.Drawing.Point($targetRect.Left, $targetRect.Top)
        $form.Size = New-Object System.Drawing.Size(($targetRect.Right - $targetRect.Left), ($targetRect.Bottom - $targetRect.Top))
    }
}
if ($X -ne -2147483648 -or $Y -ne -2147483648) {
    $form.StartPosition = 'Manual'
    if ($X -ne -2147483648 -and $Y -ne -2147483648) { $form.Location = New-Object System.Drawing.Point($X, $Y) }
}
if ($Width -gt 0) { $form.Width = $Width }
if ($Height -gt 0) { $form.Height = $Height }
$form.KeyPreview = $true

$toolbar = New-Object System.Windows.Forms.Panel
$toolbar.Name = 'mainToolbar'
$toolbar.Dock = 'Top'
$toolbar.Height = 44
$toolbar.BackColor = [System.Drawing.Color]::FromArgb(245, 245, 245)
$form.Controls.Add($toolbar)

function New-ToolbarButton([string]$name, [string]$text, [int]$x) {
    $button = New-Object System.Windows.Forms.Button
    $button.Name = $name
    $button.Text = $text
    $button.AccessibleName = $text
    $button.Location = New-Object System.Drawing.Point($x, 8)
    $button.Size = New-Object System.Drawing.Size(88, 28)
    $toolbar.Controls.Add($button)
    return $button
}

$openVolume = New-ToolbarButton 'openVolume' '打开' 10
$modeSurface = New-Object System.Windows.Forms.CheckBox
$modeSurface.Name = 'mode-Surface'
$modeSurface.Text = '表面测定'
$modeSurface.AccessibleName = '表面测定'
$modeSurface.Location = New-Object System.Drawing.Point(110, 12)
$modeSurface.Size = New-Object System.Drawing.Size(100, 24)
$toolbar.Controls.Add($modeSurface)
$settingsButton = New-ToolbarButton 'settingsMenu' '设置' 220

$tree = New-Object System.Windows.Forms.TreeView
$tree.Name = 'tree'
$tree.AccessibleName = '对象与结果目录'
$tree.Location = New-Object System.Drawing.Point(12, 56)
$tree.Size = New-Object System.Drawing.Size(240, 620)
$form.Controls.Add($tree)

$importPanel = New-Object System.Windows.Forms.Panel
$importPanel.Name = 'prototypePage_import'
$importPanel.Location = New-Object System.Drawing.Point(270, 56)
$importPanel.Size = New-Object System.Drawing.Size(800, 620)
$importPanel.BackColor = [System.Drawing.Color]::White
$form.Controls.Add($importPanel)

$surfacePanel = New-Object System.Windows.Forms.Panel
$surfacePanel.Name = 'prototypePage_surface'
$surfacePanel.Location = New-Object System.Drawing.Point(270, 56)
$surfacePanel.Size = New-Object System.Drawing.Size(800, 620)
$surfacePanel.BackColor = [System.Drawing.Color]::White
$surfacePanel.Visible = $false
$form.Controls.Add($surfacePanel)

function New-Label($parent, [string]$text, [int]$x, [int]$y, [int]$w = 200) {
    $label = New-Object System.Windows.Forms.Label
    $label.Text = $text
    $label.Location = New-Object System.Drawing.Point($x, $y)
    $label.Size = New-Object System.Drawing.Size($w, 22)
    $parent.Controls.Add($label)
    return $label
}
function New-Edit($parent, [string]$name, [string]$text, [int]$x, [int]$y, [int]$w, [int]$tab) {
    $edit = New-Object System.Windows.Forms.TextBox
    $edit.Name = $name
    $edit.Text = $text
    $edit.Location = New-Object System.Drawing.Point($x, $y)
    $edit.Size = New-Object System.Drawing.Size($w, 24)
    $edit.TabIndex = $tab
    $parent.Controls.Add($edit)
    return $edit
}

[void](New-Label $importPanel '输入文件' 12 14)
$importFile = New-Edit $importPanel 'import-file' '' 12 38 600 0
$chooseFile = New-Object System.Windows.Forms.Button
$chooseFile.Name = 'import-file-choose'
$chooseFile.Text = '选择…'
$chooseFile.AccessibleName = '选择…'
$chooseFile.Location = New-Object System.Drawing.Point(12, 70)
$chooseFile.Size = New-Object System.Drawing.Size(600, 28)
$importPanel.Controls.Add($chooseFile)

[void](New-Label $importPanel '体素数量' 12 116)
[void](New-Label $importPanel 'X' 12 144 20)
$dim0 = New-Edit $importPanel 'import-dimension-0' '600' 40 142 120 1
[void](New-Label $importPanel 'Y' 180 144 20)
$dim1 = New-Edit $importPanel 'import-dimension-1' '1800' 208 142 120 2
[void](New-Label $importPanel 'Z' 348 144 20)
$dim2 = New-Edit $importPanel 'import-dimension-2' '600' 376 142 120 3

[void](New-Label $importPanel '体素间距 / mm' 12 184)
[void](New-Label $importPanel 'X' 12 212 20)
$spacing0 = New-Edit $importPanel 'import-spacing-0' '0.02' 40 210 120 4
[void](New-Label $importPanel 'Y' 180 212 20)
$spacing1 = New-Edit $importPanel 'import-spacing-1' '0.02' 208 210 120 5
[void](New-Label $importPanel 'Z' 348 212 20)
$spacing2 = New-Edit $importPanel 'import-spacing-2' '0.02' 376 210 120 6

$importAction = New-Object System.Windows.Forms.Button
$importAction.Name = 'import-action'
$importAction.Text = '导入并使用'
$importAction.AccessibleName = '导入并使用'
$importAction.Location = New-Object System.Drawing.Point(12, 540)
$importAction.Size = New-Object System.Drawing.Size(160, 32)
$importAction.TabIndex = 7
$importAction.Enabled = $false
$importPanel.Controls.Add($importAction)

$importStatus = New-Object System.Windows.Forms.Label
$importStatus.Name = 'import-status'
$importStatus.Text = ''
$importStatus.Location = New-Object System.Drawing.Point(190, 546)
$importStatus.Size = New-Object System.Drawing.Size(500, 24)
$importPanel.Controls.Add($importStatus)

function Update-ImportState {
    $pathOk = -not [string]::IsNullOrWhiteSpace($importFile.Text)
    $valuesOk = $true
    foreach ($edit in @($dim0, $dim1, $dim2, $spacing0, $spacing1, $spacing2)) {
        if ([string]::IsNullOrWhiteSpace($edit.Text)) { $valuesOk = $false; break }
    }
    $importAction.Enabled = ($pathOk -and $valuesOk)
}
$importFile.add_TextChanged({ Update-ImportState })
foreach ($edit in @($dim0, $dim1, $dim2, $spacing0, $spacing1, $spacing2)) { $edit.add_TextChanged({ Update-ImportState }) }
Update-ImportState

$script:dataLoaded = $false
$script:formalCount = 0
$script:fileDialog = $null

$chooseFile.add_Click({
    try {
    [IO.File]::AppendAllText($script:handlerErrorLog, ([DateTime]::UtcNow.ToString('o') + ' CLICK chooseFile' + "`n"), [Text.UTF8Encoding]::new($false))
    if ($null -ne $script:fileDialog -and -not $script:fileDialog.IsDisposed) {
        $script:fileDialog.Activate()
        return
    }
    $dialog = New-Object System.Windows.Forms.Form
    $dialog.Text = '选择数据文件'
    $dialog.Name = '选择数据文件'
    $dialog.Width = 640
    $dialog.Height = 180
    $dialog.StartPosition = 'CenterParent'
    $dialog.FormBorderStyle = 'FixedDialog'
    $dialog.MaximizeBox = $false
    $dialog.MinimizeBox = $false
    $dialogLabel = New-Object System.Windows.Forms.Label
    $dialogLabel.Text = '文件名(N):'
    $dialogLabel.Location = New-Object System.Drawing.Point(12, 18)
    $dialogLabel.Size = New-Object System.Drawing.Size(100, 22)
    $dialog.Controls.Add($dialogLabel)
    $dialogEdit = New-Object System.Windows.Forms.TextBox
    $dialogEdit.Name = '1148'
    $dialogEdit.AccessibleName = '文件名(N):'
    $dialogEdit.Location = New-Object System.Drawing.Point(120, 16)
    $dialogEdit.Size = New-Object System.Drawing.Size(480, 24)
    $dialog.Controls.Add($dialogEdit)
    $openButton = New-Object System.Windows.Forms.Button
    $openButton.Name = '1'
    $openButton.Text = '打开(O)'
    $openButton.AccessibleName = '打开(O)'
    $openButton.Location = New-Object System.Drawing.Point(520, 90)
    $openButton.Size = New-Object System.Drawing.Size(100, 30)
    $dialog.Controls.Add($openButton)
    $cancelButton = New-Object System.Windows.Forms.Button
    $cancelButton.Name = '2'
    $cancelButton.Text = '取消'
    $cancelButton.Location = New-Object System.Drawing.Point(410, 90)
    $cancelButton.Size = New-Object System.Drawing.Size(100, 30)
    $dialog.Controls.Add($cancelButton)
    $script:syntheticDialog = $dialog
    $script:syntheticDialogEdit = $dialogEdit
    [IO.File]::AppendAllText($script:handlerErrorLog, ([DateTime]::UtcNow.ToString('o') + ' BEFORE_SHOW handle=' + $dialog.Handle + "`n"), [Text.UTF8Encoding]::new($false))
    $openButton.add_Click({
        try {
        $importFile.Text = $script:syntheticDialogEdit.Text
        Update-ImportState
        $script:syntheticDialog.Close()
        } catch { Write-HandlerError 'openButton' $_ }
    })
    $cancelButton.add_Click({ $dialog.Close() })
    $dialog.add_FormClosed({ $script:fileDialog = $null })
    $script:fileDialog = $dialog
    $dialog.Show($form)
    [IO.File]::AppendAllText($script:handlerErrorLog, ([DateTime]::UtcNow.ToString('o') + ' AFTER_SHOW visible=' + $dialog.Visible + ' handle=' + $dialog.Handle + ' bounds=' + $dialog.Bounds.ToString() + "`n"), [Text.UTF8Encoding]::new($false))
    $dialogEdit.Focus()
    [IO.File]::AppendAllText($script:handlerErrorLog, ([DateTime]::UtcNow.ToString('o') + ' AFTER_FOCUS visible=' + $dialog.Visible + ' disposed=' + $dialog.IsDisposed + "`n"), [Text.UTF8Encoding]::new($false))
    } catch { Write-HandlerError 'chooseFile' $_ }
})

$importAction.add_Click({
    if (-not $importAction.Enabled) { return }
    $root = $null
    foreach ($node in $tree.Nodes) { if ($node.Text -eq '781x810x1637_0.035') { $root = $node; break } }
    if ($null -eq $root) {
        $root = $tree.Nodes.Add('781x810x1637_0.035')
        [void]$root.Nodes.Add('体数据')
        $root.Expand()
    }
    $script:dataLoaded = $true
    $importStatus.Text = '读取文件 781x810x1637_0.035.raw'
    $importStatus.Text = '导入完成'
})

$surfaceLabel = New-Object System.Windows.Forms.Label
$surfaceLabel.Name = 'surface-result-label'
$surfaceLabel.Text = '表面结果'
$surfaceLabel.Location = New-Object System.Drawing.Point(12, 14)
$surfaceLabel.Size = New-Object System.Drawing.Size(200, 22)
$surfacePanel.Controls.Add($surfaceLabel)

$surfaceStatus = New-Object System.Windows.Forms.Label
$surfaceStatus.Name = 'surface-status'
$surfaceStatus.Text = '尚无正式表面'
$surfaceStatus.Location = New-Object System.Drawing.Point(12, 40)
$surfaceStatus.Size = New-Object System.Drawing.Size(400, 22)
$surfacePanel.Controls.Add($surfaceStatus)

$surfaceRun = New-Object System.Windows.Forms.Button
$surfaceRun.Name = 'surface-run'
$surfaceRun.Text = '生成表面'
$surfaceRun.AccessibleName = '生成表面'
$surfaceRun.Location = New-Object System.Drawing.Point(12, 540)
$surfaceRun.Size = New-Object System.Drawing.Size(160, 32)
$surfaceRun.Enabled = $false
$surfacePanel.Controls.Add($surfaceRun)

$surfaceActionsToggle = New-Object System.Windows.Forms.CheckBox
$surfaceActionsToggle.Name = 'surface-actions-toggle'
$surfaceActionsToggle.Text = '▸ 采样与文件导出'
$surfaceActionsToggle.AccessibleName = '▸ 采样与文件导出'
$surfaceActionsToggle.Location = New-Object System.Drawing.Point(12, 300)
$surfaceActionsToggle.Size = New-Object System.Drawing.Size(220, 24)
$surfacePanel.Controls.Add($surfaceActionsToggle)

$surfaceActionsPanel = New-Object System.Windows.Forms.Panel
$surfaceActionsPanel.Name = 'surface-actions'
$surfaceActionsPanel.Location = New-Object System.Drawing.Point(12, 330)
$surfaceActionsPanel.Size = New-Object System.Drawing.Size(600, 180)
$surfaceActionsPanel.Visible = $false
$surfacePanel.Controls.Add($surfaceActionsPanel)

$showSurface = New-Object System.Windows.Forms.CheckBox
$showSurface.Name = 'show-current-surface'
$showSurface.Text = '显示当前表面'
$showSurface.Location = New-Object System.Drawing.Point(8, 8)
$showSurface.Size = New-Object System.Drawing.Size(180, 24)
$surfaceActionsPanel.Controls.Add($showSurface)
$viewConnected = New-Object System.Windows.Forms.Button
$viewConnected.Name = 'view-connected'
$viewConnected.Text = '查看连通对象'
$viewConnected.Location = New-Object System.Drawing.Point(8, 40)
$viewConnected.Size = New-Object System.Drawing.Size(160, 30)
$surfaceActionsPanel.Controls.Add($viewConnected)
$exportButton = New-Object System.Windows.Forms.Button
$exportButton.Name = 'export'
$exportButton.Text = '导出'
$exportButton.Location = New-Object System.Drawing.Point(180, 40)
$exportButton.Size = New-Object System.Drawing.Size(100, 30)
$surfaceActionsPanel.Controls.Add($exportButton)

$surfaceActionsToggle.add_CheckedChanged({
    $surfaceActionsPanel.Visible = $surfaceActionsToggle.Checked
})

$openVolume.add_Click({
    $importPanel.Visible = $true
    $surfacePanel.Visible = $false
})
$modeSurface.add_CheckedChanged({
    if ($modeSurface.Checked) {
        $importPanel.Visible = $false
        $surfacePanel.Visible = $true
        $surfacePanel.BringToFront()
        $surfaceRun.Enabled = $script:dataLoaded
    } else {
        $surfacePanel.Visible = $false
        $importPanel.Visible = $true
    }
})

$surfaceRun.add_Click({
    if (-not $script:dataLoaded) { return }
    $root = $null
    foreach ($node in $tree.Nodes) { if ($node.Text -eq '781x810x1637_0.035') { $root = $node; break } }
    if ($null -eq $root) { return }
    $surfaceNode = $null
    foreach ($node in $root.Nodes) { if ($node.Text -eq '表面') { $surfaceNode = $node; break } }
    if ($null -eq $surfaceNode) { $surfaceNode = $root.Nodes.Add('表面') }
    $script:formalCount++
    $indexNode = $surfaceNode.Nodes.Add([string]$script:formalCount)
    $formalNode = $indexNode.Nodes.Add('表面' + [string]$script:formalCount)
    if ($script:formalCount -eq 1) { [void]$formalNode.Nodes.Add('结果') }
    $surfaceNode.Expand()
    $indexNode.Expand()
    $surfaceStatus.Text = '当前正式表面'
    $surfaceRun.Enabled = $true
})

$contextMenu = New-Object System.Windows.Forms.ContextMenuStrip
foreach ($text in @('查看报告', '属性', '读取表面采样点', '显示此对象', '隐藏此对象', '进入计量对齐', '清除结果', '将阈值复制到视图', '将阈值复制到孔隙分析', '将阈值复制到零件分割', '卸载数据或结果')) {
    [void]$contextMenu.Items.Add($text)
}
$tree.ContextMenuStrip = $contextMenu
$tree.add_NodeMouseClick({
    param($sender, $eventArgs)
    if ($eventArgs.Button -eq [System.Windows.Forms.MouseButtons]::Right) {
        $tree.SelectedNode = $eventArgs.Node
        $contextMenu.Show($tree, [System.Windows.Forms.Cursor]::Position)
    }
})

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 200
$timer.add_Tick({
    if (Test-Path -LiteralPath $StopPath) {
        $timer.Stop()
        $form.Close()
    }
})

$form.add_Shown({
    $ready = [ordered]@{ pid = $PID; hwnd = [int64]$form.Handle; title = $form.Text; at = [DateTime]::UtcNow.ToString('o') }
    [IO.File]::WriteAllText($ReadyPath, ($ready | ConvertTo-Json -Compress), [Text.UTF8Encoding]::new($false))
    $timer.Start()
    $form.Activate()
})
$form.add_FormClosed({
    $exit = [ordered]@{ at = [DateTime]::UtcNow.ToString('o'); pid = $PID; hwnd = [int64]$form.Handle }
    [IO.File]::WriteAllText((Join-Path (Split-Path -Parent $ReadyPath) 'window-exit.json'), ($exit | ConvertTo-Json -Compress), [Text.UTF8Encoding]::new($false))
})

[System.Windows.Forms.Application]::Run($form)
