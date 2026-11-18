$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')

$script:Sec215ActionUiaLoaded = $false
$script:Sec215ActionInputEvidence = New-Object System.Collections.Generic.List[object]
$script:Sec215ActionSendAttemptCount = 0
$script:Sec215ActionSendSuccessCount = 0
$script:Sec215ActionPressedKeys = New-Object System.Collections.Generic.List[object]
$script:Sec215ActionPressedMouse = New-Object System.Collections.Generic.List[object]
$script:Sec215ActionFocusAttempts = New-Object System.Collections.Generic.List[object]
$script:Sec215ActionExpectedIdentity = $null
$script:Sec215ActionFocusOwnershipRequired = $false
$script:Sec215ActionNativeSource = @'
using System;
using System.Runtime.InteropServices;

public static class Sec215ActionNative
{
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    public struct POINT { public int X; public int Y; }

    [StructLayout(LayoutKind.Sequential)]
    public struct CURSORRESULT
    {
        public bool SetOk;
        public bool ReadOk;
        public int RequestedX;
        public int RequestedY;
        public int ActualX;
        public int ActualY;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct CURSORPOS
    {
        public bool ReadOk;
        public int X;
        public int Y;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MOUSEINPUT { public int dx; public int dy; public uint mouseData; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }

    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }

    [StructLayout(LayoutKind.Sequential)]
    public struct HARDWAREINPUT { public uint uMsg; public ushort wParamL; public ushort wParamH; }

    [StructLayout(LayoutKind.Explicit)]
    public struct InputUnion
    {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
        [FieldOffset(0)] public HARDWAREINPUT hi;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct INPUT { public uint type; public InputUnion U; }

    public const uint INPUT_MOUSE = 0;
    public const uint INPUT_KEYBOARD = 1;
    public const uint KEYEVENTF_KEYUP = 0x0002;
    public const uint KEYEVENTF_UNICODE = 0x0004;
    public const uint MOUSEEVENTF_LEFTDOWN = 0x0002;
    public const uint MOUSEEVENTF_LEFTUP = 0x0004;
    public const uint MOUSEEVENTF_RIGHTDOWN = 0x0008;
    public const uint MOUSEEVENTF_RIGHTUP = 0x0010;

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll")]
    public static extern IntPtr WindowFromPoint(POINT point);

    [DllImport("user32.dll")]
    public static extern IntPtr GetAncestor(IntPtr hWnd, uint gaFlags);

    [DllImport("user32.dll")]
    public static extern bool AttachThreadInput(uint idAttach, uint idAttachTo, bool fAttach);

    [DllImport("kernel32.dll")]
    public static extern uint GetCurrentThreadId();

    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int X, int Y);

    [DllImport("user32.dll")]
    public static extern bool GetCursorPos(out POINT point);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);

    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    public static uint SendUnicodeText(string text)
    {
        uint sent = 0;
        foreach (char c in text)
        {
            INPUT down = new INPUT();
            down.type = INPUT_KEYBOARD;
            down.U.ki.wScan = c;
            down.U.ki.dwFlags = KEYEVENTF_UNICODE;
            INPUT up = down;
            up.U.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            INPUT[] pair = new INPUT[] { down, up };
            sent += SendInput(2, pair, Marshal.SizeOf(typeof(INPUT)));
        }
        return sent;
    }

    public static uint SendVirtualKey(ushort vk, bool keyUp)
    {
        INPUT input = new INPUT();
        input.type = INPUT_KEYBOARD;
        input.U.ki.wVk = vk;
        input.U.ki.dwFlags = keyUp ? KEYEVENTF_KEYUP : 0;
        INPUT[] one = new INPUT[] { input };
        return SendInput(1, one, Marshal.SizeOf(typeof(INPUT)));
    }

    public static CURSORRESULT MoveCursorAndRead(int x, int y)
    {
        CURSORRESULT result = new CURSORRESULT();
        result.RequestedX = x;
        result.RequestedY = y;
        result.SetOk = SetCursorPos(x, y);
        POINT point;
        result.ReadOk = GetCursorPos(out point);
        result.ActualX = point.X;
        result.ActualY = point.Y;
        return result;
    }

    public static CURSORPOS TryGetCursorPoint()
    {
        CURSORPOS result = new CURSORPOS();
        POINT point;
        result.ReadOk = GetCursorPos(out point);
        result.X = point.X;
        result.Y = point.Y;
        return result;
    }

    public static uint MouseButtonCurrent(bool right, bool up)
    {
        INPUT input = new INPUT();
        input.type = INPUT_MOUSE;
        input.U.mi.dwFlags = right
            ? (up ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_RIGHTDOWN)
            : (up ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN);
        INPUT[] one = new INPUT[] { input };
        return SendInput(1, one, Marshal.SizeOf(typeof(INPUT)));
    }

    public static bool SetForegroundWindowHard(IntPtr hWnd)
    {
        if (IsWindow(hWnd) == false) return false;
        if (SetForegroundWindow(hWnd)) return true;
        uint foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), out uint ignored);
        uint currentThread = GetCurrentThreadId();
        bool attached = false;
        try
        {
            if (foregroundThread != 0 && foregroundThread != currentThread)
                attached = AttachThreadInput(currentThread, foregroundThread, true);
            return SetForegroundWindow(hWnd);
        }
        finally
        {
            if (attached) AttachThreadInput(currentThread, foregroundThread, false);
        }
    }
}
'@

function Initialize-Sec215ActionUia {
    if ($script:Sec215ActionUiaLoaded) { return }
    Add-Type -AssemblyName UIAutomationClient -ErrorAction Stop
    Add-Type -AssemblyName UIAutomationTypes -ErrorAction Stop
    if (-not ('Sec215ActionNative' -as [type])) {
        Add-Type -TypeDefinition $script:Sec215ActionNativeSource -Language CSharp -ErrorAction Stop
    }
    $script:Sec215ActionUiaLoaded = $true
}

function Get-Sec215ActionTopWindow {
    param(
        [int]$ProcessId = 0,
        [string]$ProcessName = '',
        [string]$TitleContains = '',
        [string]$ExactName = ''
    )
    Initialize-Sec215ActionUia
    $condition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Window)
    # Owned WinForms/Qt dialogs can be nested under the owner window in the UIA tree,
    # so search root children first and then descendants (dedupe by runtime id).
    $candidates = New-Object System.Collections.Generic.List[object]
    foreach ($window in @([System.Windows.Automation.AutomationElement]::RootElement.FindAll([System.Windows.Automation.TreeScope]::Children, $condition))) { $candidates.Add($window) }
    if ($ExactName -or -not [string]::IsNullOrWhiteSpace($TitleContains)) {
        foreach ($window in @([System.Windows.Automation.AutomationElement]::RootElement.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition))) { $candidates.Add($window) }
    }
    $seen = @{}
    foreach ($window in $candidates) {
        try {
            $runtimeId = ($window.GetRuntimeId() -join '.')
            if ($runtimeId -and $seen.ContainsKey($runtimeId)) { continue }
            $seen[$runtimeId] = $true
        } catch {}
        $current = $window.Current
        if ($ProcessId -gt 0 -and [int]$current.ProcessId -ne $ProcessId) { continue }
        if ($ProcessName) {
            try {
                $p = Get-Process -Id ([int]$current.ProcessId) -ErrorAction Stop
                if (($p.ProcessName + '.exe') -ne $ProcessName) { continue }
            } catch { continue }
        }
        if ($ExactName -and [string]$current.Name -ne $ExactName) { continue }
        if ($TitleContains -and ([string]$current.Name).IndexOf($TitleContains, [StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
        return $window
    }
    return $null
}

function Get-Sec215ActionWindowHandle {
    param($Window)
    if ($null -eq $Window) { return [IntPtr]::Zero }
    return [IntPtr][int]$Window.Current.NativeWindowHandle
}

function Reset-Sec215ActionInputEvidence {
    $script:Sec215ActionInputEvidence.Clear()
}

function Reset-Sec215ActionInputState {
    $script:Sec215ActionInputEvidence.Clear()
    $script:Sec215ActionSendAttemptCount = 0
    $script:Sec215ActionSendSuccessCount = 0
    $script:Sec215ActionPressedKeys.Clear()
    $script:Sec215ActionPressedMouse.Clear()
    $script:Sec215ActionFocusAttempts.Clear()
    $script:Sec215ActionExpectedIdentity = $null
}

function Set-Sec215ActionFocusOwnershipRequired {
    param([bool]$Required)
    $script:Sec215ActionFocusOwnershipRequired = $Required
}

function Set-Sec215ActionExpectedProcessIdentity {
    param([Parameter(Mandatory = $true)][int]$ProcessId)    try {
        $process = Get-Process -Id $ProcessId -ErrorAction Stop
        if ([string]::IsNullOrWhiteSpace([string]$process.Path)) {
            $script:Sec215ActionExpectedIdentity = $null
            return $false
        }
        $script:Sec215ActionExpectedIdentity = [ordered]@{
            pid = $ProcessId
            processStartTimeUtc = $process.StartTime.ToUniversalTime().ToString('o')
            executablePath = [string]$process.Path
        }
        return $true
    } catch {
        $script:Sec215ActionExpectedIdentity = $null
        return $false
    }
}

function Get-Sec215ActionInputEvidence {
    return @($script:Sec215ActionInputEvidence.ToArray())
}

function Resolve-Sec215ActionGuardResult {
    param([int]$ExitCode, [string]$FormalPath = '', $FormalResult = $null, [string]$FailurePath = '', $FailureResult = $null)
    $selected = 'none'
    $path = ''
    $result = $null
    $reason = ''
    if ($ExitCode -ne 0) {
        if ($null -ne $FailureResult) { $selected = 'failure'; $path = $FailurePath; $result = $FailureResult; $reason = 'this-round failure result' }
        else { $reason = 'this-round failure result missing' }
    } else {
        if ($null -ne $FormalResult) { $selected = 'formal'; $path = $FormalPath; $result = $FormalResult; $reason = 'formal result' }
        else { $reason = 'formal result missing' }
    }
    return [ordered]@{ selected = $selected; path = $path; result = $result; reason = $reason }
}

# Traceable record for one guard-negative child run: exit code, redirected stdout, redirected
# stderr and whether the result file was produced/parsed. A missing result is explicit.
function New-Sec215ActionGuardInvocationRecord {
    param([int]$ExitCode, [string]$StdoutPath, [string]$StderrPath, [string]$ResultPath, $Result,
          [string]$FormalPath = '', $FormalResult = $null, [string]$FailurePath = '', $FailureResult = $null, [string]$Selected = 'none')
    function Get-StreamRecord([string]$Path) {
        if (-not [string]::IsNullOrWhiteSpace($Path) -and (Test-Path -LiteralPath $Path -PathType Leaf)) {
            $file = Get-Item -LiteralPath $Path
            return [ordered]@{ path = $Path; exists = $true; bytes = [int64]$file.Length; sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }
        }
        return [ordered]@{ path = $Path; exists = $false; bytes = 0; sha256 = $null }
    }
    function Get-ArtifactRecord([string]$Path, $Parsed) {
        $stream = Get-StreamRecord $Path
        return [ordered]@{ path = $stream.path; exists = $stream.exists; bytes = $stream.bytes; sha256 = $stream.sha256; parsed = ($null -ne $Parsed); pass = if ($null -ne $Parsed) { [bool]$Parsed.pass } else { $null } }
    }
    $resultExists = (-not [string]::IsNullOrWhiteSpace($ResultPath)) -and (Test-Path -LiteralPath $ResultPath -PathType Leaf)
    return [ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        exitCode = $ExitCode
        stdout = Get-StreamRecord $StdoutPath
        stderr = Get-StreamRecord $StderrPath
        result = [ordered]@{ path = $ResultPath; exists = $resultExists; parsed = ($null -ne $Result); pass = if ($null -ne $Result) { [bool]$Result.pass } else { $null } }
        formal = Get-ArtifactRecord $FormalPath $FormalResult
        failure = Get-ArtifactRecord $FailurePath $FailureResult
        selected = $Selected
        missingResult = ($null -eq $Result)
    }
}

# One action attempt for the harness summary. Missing or partial result JSON leaves the
# affected fields null (unknown); they are never synthesized as zero or false.
function New-Sec215ActionAttemptRecord {
    param([string]$IntentId, [int]$ExitCode, [string]$ResultPath, $RegisteredTarget, $Result)
    function Get-RecordField($Object, [string]$Name) {
        if ($null -eq $Object) { return [ordered]@{ found = $false; value = $null } }
        if ($Object -is [System.Collections.IDictionary]) {
            if ($Object.Contains($Name)) { return [ordered]@{ found = $true; value = $Object[$Name] } }
            return [ordered]@{ found = $false; value = $null }
        }
        $property = $Object.PSObject.Properties[$Name]
        if ($null -ne $property) { return [ordered]@{ found = $true; value = $property.Value } }
        return [ordered]@{ found = $false; value = $null }
    }
    $known = ($null -ne $Result)
    $fieldSuccess = Get-RecordField $Result 'success'
    $fieldStopRequired = Get-RecordField $Result 'stopRequired'
    $fieldInputSent = Get-RecordField $Result 'inputSent'
    $fieldSendAttemptCount = Get-RecordField $Result 'sendAttemptCount'
    $fieldSendSuccessCount = Get-RecordField $Result 'sendSuccessCount'
    $fieldPressedKeys = Get-RecordField $Result 'pressedKeys'
    $fieldUnreleasedKeyCount = Get-RecordField $Result 'unreleasedKeyCount'
    $fieldPressedMouse = Get-RecordField $Result 'pressedMouse'
    $fieldUnreleasedMouseCount = Get-RecordField $Result 'unreleasedMouseCount'
    $fieldSelectorUsed = Get-RecordField $Result 'selectorUsed'
    $fieldSelectorTrace = Get-RecordField $Result 'selectorTrace'
    $fieldForegroundAfter = Get-RecordField $Result 'foregroundAfter'
    $fieldFocusedAfter = Get-RecordField $Result 'focusedAfter'
    $fieldScreenshot = Get-RecordField $Result 'screenshot'
    $fieldScreenshotStatus = Get-RecordField $Result 'screenshotStatus'
    $fieldError = Get-RecordField $Result 'error'
    # Assign array fields outside if-expressions so a known empty list stays [] instead of
    # collapsing to null through empty pipeline output.
    $selectorTraceValue = $null
    if ($known -and $fieldSelectorTrace.found -and $null -ne $fieldSelectorTrace.value) { $selectorTraceValue = @($fieldSelectorTrace.value) }
    $pressedKeysValue = $null
    if ($fieldPressedKeys.found -and $null -ne $fieldPressedKeys.value) { $pressedKeysValue = @($fieldPressedKeys.value) }
    $pressedMouseValue = $null
    if ($fieldPressedMouse.found -and $null -ne $fieldPressedMouse.value) { $pressedMouseValue = @($fieldPressedMouse.value) }
    return [ordered]@{
        intentId = $IntentId
        exitCode = $ExitCode
        resultPath = $ResultPath
        registeredTarget = $RegisteredTarget
        resultAvailable = $known
        selectorUsed = if ($known -and $fieldSelectorUsed.found -and $null -ne $fieldSelectorUsed.value) { [string]$fieldSelectorUsed.value } else { $null }
        selectorTrace = $selectorTraceValue
        success = if ($fieldSuccess.found -and $null -ne $fieldSuccess.value) { [bool]$fieldSuccess.value } else { $null }
        stopRequired = if ($fieldStopRequired.found -and $null -ne $fieldStopRequired.value) { [bool]$fieldStopRequired.value } else { $null }
        inputSent = if ($fieldInputSent.found -and $null -ne $fieldInputSent.value) { [bool]$fieldInputSent.value } else { $null }
        sendAttemptCount = if ($fieldSendAttemptCount.found -and $null -ne $fieldSendAttemptCount.value) { [int]$fieldSendAttemptCount.value } else { $null }
        sendSuccessCount = if ($fieldSendSuccessCount.found -and $null -ne $fieldSendSuccessCount.value) { [int]$fieldSendSuccessCount.value } else { $null }
        pressedKeys = $pressedKeysValue
        unreleasedKeyCount = if ($fieldUnreleasedKeyCount.found -and $null -ne $fieldUnreleasedKeyCount.value) { [int]$fieldUnreleasedKeyCount.value } else { $null }
        pressedMouse = $pressedMouseValue
        unreleasedMouseCount = if ($fieldUnreleasedMouseCount.found -and $null -ne $fieldUnreleasedMouseCount.value) { [int]$fieldUnreleasedMouseCount.value } else { $null }
        foregroundAfter = if ($known) { $fieldForegroundAfter.value } else { $null }
        focusedAfter = if ($known) { $fieldFocusedAfter.value } else { $null }
        screenshot = if ($known -and $fieldScreenshot.found -and $null -ne $fieldScreenshot.value) { [string]$fieldScreenshot.value } else { $null }
        screenshotStatus = if ($known) { $fieldScreenshotStatus.value } else { $null }
        error = if ($known -and $fieldError.found -and $null -ne $fieldError.value) { [string]$fieldError.value } else { $null }
    }
}

function Reset-Sec215ActionSendCount {
    $script:Sec215ActionSendAttemptCount = 0
    $script:Sec215ActionSendSuccessCount = 0
}

function Get-Sec215ActionSendAttemptCount {
    return [int]$script:Sec215ActionSendAttemptCount
}

function Get-Sec215ActionSendSuccessCount {
    return [int]$script:Sec215ActionSendSuccessCount
}

function Get-Sec215ActionSendCount {
    return [int]$script:Sec215ActionSendAttemptCount
}

function Add-Sec215ActionSendAttempt {
    $script:Sec215ActionSendAttemptCount++
}

function Add-Sec215ActionSendCount {
    $script:Sec215ActionSendAttemptCount++
}

function Add-Sec215ActionSendSuccess {
    $script:Sec215ActionSendSuccessCount++
}

function Register-Sec215ActionPressedKey {
    param([int]$VirtualKey, [string]$Stage)
    $script:Sec215ActionPressedKeys.Add([ordered]@{ virtualKey = $VirtualKey; stage = $Stage; at = Get-Sec215UtcNow })
}

function Unregister-Sec215ActionPressedKey {
    param([int]$VirtualKey)
    for ($i = $script:Sec215ActionPressedKeys.Count - 1; $i -ge 0; $i--) {
        if ([int]$script:Sec215ActionPressedKeys[$i].virtualKey -eq $VirtualKey) {
            $script:Sec215ActionPressedKeys.RemoveAt($i)
            return $true
        }
    }
    return $false
}

function Get-Sec215ActionPressedKeys {
    return @($script:Sec215ActionPressedKeys.ToArray())
}

function Get-Sec215ActionUnreleasedKeyCount {
    return [int]$script:Sec215ActionPressedKeys.Count
}

function Register-Sec215ActionPressedMouse {
    param([string]$Button, [int]$X, [int]$Y, [string]$Stage)
    $script:Sec215ActionPressedMouse.Add([ordered]@{ button = $Button; x = $X; y = $Y; stage = $Stage; at = Get-Sec215UtcNow })
}

function Unregister-Sec215ActionPressedMouse {
    param([string]$Button)
    for ($i = $script:Sec215ActionPressedMouse.Count - 1; $i -ge 0; $i--) {
        if ([string]$script:Sec215ActionPressedMouse[$i].button -eq $Button) {
            $script:Sec215ActionPressedMouse.RemoveAt($i)
            return $true
        }
    }
    return $false
}

function Get-Sec215ActionPressedMouse {
    return @($script:Sec215ActionPressedMouse.ToArray())
}

function Get-Sec215ActionUnreleasedMouseCount {
    return [int]$script:Sec215ActionPressedMouse.Count
}

function Get-Sec215ActionFocusEvidence {
    return @($script:Sec215ActionFocusAttempts.ToArray())
}

function Get-Sec215ActionHitTest {
    param([int]$X, [int]$Y)
    Initialize-Sec215ActionUia
    $point = New-Object Sec215ActionNative+POINT
    $point.X = $X
    $point.Y = $Y
    $hit = [Sec215ActionNative]::WindowFromPoint($point)
    $root = if ($hit -ne [IntPtr]::Zero) { [Sec215ActionNative]::GetAncestor($hit, 2) } else { [IntPtr]::Zero }
    $processId = 0
    if ($root -ne [IntPtr]::Zero) { try { [void][Sec215ActionNative]::GetWindowThreadProcessId($root, [ref]$processId) } catch {} }
    return [ordered]@{ x = $X; y = $Y; hitHwnd = [int64]$hit; rootHwnd = [int64]$root; processId = [int]$processId }
}

function Get-Sec215ActionCursorPosition {
    Initialize-Sec215ActionUia
    $point = [Sec215ActionNative]::TryGetCursorPoint()
    return [ordered]@{ ok = [bool]$point.ReadOk; x = [int]$point.X; y = [int]$point.Y }
}

function Move-Sec215ActionCursor {
    param([int]$X, [int]$Y, [string]$Stage, $Window = $null, [int]$ExpectedProcessId = 0)
    function Restore-Sec215ActionCursorOrigin([object]$Before, [string]$RestoreStage) {
        if (-not $Before.ok) {
            $script:Sec215ActionInputEvidence.Add([ordered]@{
                schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($RestoreStage + '.cursor-restore-skipped'); ok = $false
                beforeOk = $false; reasons = @('cursor origin unavailable; restore skipped')
            })
            return
        }
        $restore = [Sec215ActionNative]::MoveCursorAndRead([int]$Before.x, [int]$Before.y)
        $script:Sec215ActionInputEvidence.Add([ordered]@{
            schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($RestoreStage + '.cursor-restore')
            ok = ([bool]$restore.SetOk -and [bool]$restore.ReadOk -and [int]$restore.ActualX -eq [int]$Before.x -and [int]$restore.ActualY -eq [int]$Before.y)
            requestedX = [int]$Before.x; requestedY = [int]$Before.y; setOk = [bool]$restore.SetOk; readOk = [bool]$restore.ReadOk
            actualX = [int]$restore.ActualX; actualY = [int]$restore.ActualY; beforeOk = $true; reasons = @()
        })
    }
    $before = Get-Sec215ActionCursorPosition
    $move = [Sec215ActionNative]::MoveCursorAndRead($X, $Y)
    $honored = ([bool]$move.SetOk -and [bool]$move.ReadOk -and [int]$move.ActualX -eq $X -and [int]$move.ActualY -eq $Y)
    $record = [ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($Stage + '.cursor'); ok = $honored
        requestedX = $X; requestedY = $Y; setOk = [bool]$move.SetOk; readOk = [bool]$move.ReadOk
        actualX = [int]$move.ActualX; actualY = [int]$move.ActualY; beforeOk = [bool]$before.ok
        beforeX = [int]$before.x; beforeY = [int]$before.y
        reasons = if ($honored) { @() } else { @('cursor position not honored') }
    }
    $script:Sec215ActionInputEvidence.Add($record)
    if (-not $honored) {
        Restore-Sec215ActionCursorOrigin $before $Stage
        throw ('cursor position not honored (' + $Stage + '): requested ' + $X + ',' + $Y + ' actual ' + [int]$move.ActualX + ',' + [int]$move.ActualY)
    }
    $hit = Get-Sec215ActionHitTest ([int]$move.ActualX) ([int]$move.ActualY)
    try {
        $null = Assert-Sec215ActionInputGuard -Window $Window -ExpectedProcessId $ExpectedProcessId -Stage ($Stage + '.cursor-actual') -HitTest $hit -RequireHitTest $true
    } catch {
        Restore-Sec215ActionCursorOrigin $before $Stage
        throw
    }
    return [ordered]@{ x = [int]$move.ActualX; y = [int]$move.ActualY; hit = $hit }
}

function Get-Sec215ActionForegroundInfo {
    Initialize-Sec215ActionUia
    $handle = [Sec215ActionNative]::GetForegroundWindow()
    $processId = 0
    try { [void][Sec215ActionNative]::GetWindowThreadProcessId($handle, [ref]$processId) } catch {}
    $title = $null
    try {
        $element = [System.Windows.Automation.AutomationElement]::FromHandle($handle)
        if ($null -ne $element) { $title = [string]$element.Current.Name }
    } catch {}
    return [ordered]@{ hwnd = [int64]$handle; processId = [int]$processId; title = $title }
}

function Get-Sec215ActionOwnerWindow {
    param($Element)
    if ($null -eq $Element) { return $null }
    $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
    $cursor = $Element
    while ($null -ne $cursor) {
        $type = ([string]$cursor.Current.ControlType.ProgrammaticName).Replace('ControlType.', '')
        if ($type -eq 'Window') { return $cursor }
        $cursor = $walker.GetParent($cursor)
    }
    return $null
}

function Test-Sec215ActionOcclusionAttribution {
    param($Guard, [int64]$ExpectedDecoyHwnd = 0, [int]$ExpectedDecoyPid = 0, [int64]$ExpectedWindowHwnd = 0)
    if ($null -eq $Guard) { return $false }
    $hitRoot = [int64]$Guard.hitRootHwnd
    $hitPid = [int]$Guard.hitPid
    return ($ExpectedDecoyHwnd -gt 0 -and $ExpectedDecoyPid -gt 0 -and $hitRoot -gt 0 -and $hitPid -gt 0 -and
        [int64]$Guard.foregroundHwnd -eq $ExpectedWindowHwnd -and
        $hitRoot -eq $ExpectedDecoyHwnd -and $hitPid -eq $ExpectedDecoyPid -and
        $hitRoot -ne $ExpectedWindowHwnd)
}

function Test-Sec215ActionGuardAdmission {
    param($Guard, $GuardInvocation, [bool]$DecoyOk = $false, [int]$ExpectedCases = 7)
    $results = if ($null -ne $Guard) { @($Guard.results) } else { @() }
    $expectedNames = @('keys', 'text', 'click', 'click-point', 'keys-preempted', 'text-preempted', 'click-occluded')
    $names = @($results | ForEach-Object { [string]$_.name })
    $namesOk = ($names.Count -eq $ExpectedCases -and @($expectedNames | Where-Object { $names -contains $_ }).Count -eq $ExpectedCases)
    $stagesOk = $false
    $attributionOk = $false
    $preemptorOk = $false
    if ($null -ne $Guard) {
        function Get-CheckValues($Object) {
            if ($null -eq $Object) { return @() }
            if ($Object -is [System.Collections.IDictionary]) { return @($Object.Values) }
            return @($Object.PSObject.Properties | ForEach-Object { $_.Value })
        }
        $stageValues = @(Get-CheckValues $Guard.stageChecks)
        $attributionValues = @(Get-CheckValues $Guard.attributionChecks)
        $preemptorValues = @(Get-CheckValues $Guard.preemptorChecks)
        $stagesOk = ($stageValues.Count -eq 7 -and @($stageValues | Where-Object { $_ -ne $true }).Count -eq 0)
        $attributionOk = ($attributionValues.Count -eq 3 -and @($attributionValues | Where-Object { $_ -ne $true }).Count -eq 0)
        $preemptorOk = ($preemptorValues.Count -eq 2 -and @($preemptorValues | Where-Object { $_ -ne $true }).Count -eq 0)
    }
    $countsComplete = ($results.Count -eq $ExpectedCases -and @($results | Where-Object { $null -eq $_.sendAttemptDelta -or $null -eq $_.sendSuccessDelta -or $null -eq $_.unreleasedKeyCount -or $null -eq $_.unreleasedMouseCount }).Count -eq 0)
    $zeroSend = ($countsComplete -and @($results | Where-Object { [int]$_.sendAttemptDelta -ne 0 -or [int]$_.sendSuccessDelta -ne 0 -or [int]$_.unreleasedKeyCount -ne 0 -or [int]$_.unreleasedMouseCount -ne 0 }).Count -eq 0)
    $allThrew = ($results.Count -eq $ExpectedCases -and @($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
    $pass = ($null -ne $GuardInvocation -and $GuardInvocation.exitCode -eq 0 -and $GuardInvocation.result.exists -eq $true -and $GuardInvocation.result.parsed -eq $true -and $GuardInvocation.stdout.exists -eq $true -and $GuardInvocation.stderr.exists -eq $true -and $null -ne $Guard -and $Guard.pass -eq $true -and $allThrew -and $namesOk -and $stagesOk -and $attributionOk -and $preemptorOk -and $zeroSend -and $DecoyOk)
    return [ordered]@{
        pass = $pass; cases = $results.Count; namesOk = $namesOk; stagesOk = $stagesOk
        attributionOk = $attributionOk; preemptorOk = $preemptorOk; zeroSend = $zeroSend
        allThrew = $allThrew; countsComplete = $countsComplete; decoyOk = $DecoyOk
    }
}

function Test-Sec215ActionBlockedPrecondition {
    param($Ready, $ReadyIdentity, $LaunchIdentity, $PostIdentity, $ActionStartUtc = $null, $ActionEndUtc = $null, $EngineStartedAt = $null, $EngineCompletedAt = $null, $FocusEvidence)
    $reasons = New-Object System.Collections.Generic.List[string]
    $structureMissing = $false
    $timeInvalid = $false
    $identityMismatch = $false
    if ($null -eq $Ready) { $structureMissing = $true; $reasons.Add('ready record missing') }
    else {
        if ($Ready.activationAttempted -isnot [bool] -or $Ready.activationAttempted -ne $true) { $structureMissing = $true; $reasons.Add('activation attempt not recorded as boolean true') }
        if ($Ready.activationRefused -isnot [bool] -or $Ready.activationRefused -ne $true) { $structureMissing = $true; $reasons.Add('initial activation refusal not recorded as boolean true') }
        if ($null -eq $Ready.foregroundAfterAttempt) { $structureMissing = $true; $reasons.Add('initial foreground readback missing') }
        else {
            $parsedForeground = [int64]0
            if (-not [int64]::TryParse([string]$Ready.foregroundAfterAttempt, [ref]$parsedForeground)) { $structureMissing = $true; $reasons.Add('initial foreground readback not numeric') }
            elseif ([int64]$parsedForeground -eq [int64]$Ready.hwnd) { $structureMissing = $true; $reasons.Add('initial attempt already foreground') }
        }
        if ([int64]$Ready.hwnd -le 0 -or [int]$Ready.pid -le 0) { $structureMissing = $true; $reasons.Add('ready hwnd/pid missing') }
    }
    foreach ($pair in @(@{ name = 'ready'; identity = $ReadyIdentity }, @{ name = 'launch'; identity = $LaunchIdentity }, @{ name = 'post'; identity = $PostIdentity })) {
        if ($null -eq $pair.identity) { $structureMissing = $true; $reasons.Add($pair.name + ' identity missing'); continue }
        if ([int]$pair.identity.pid -le 0 -or [string]::IsNullOrWhiteSpace([string]$pair.identity.processStartTimeUtc) -or [string]::IsNullOrWhiteSpace([string]$pair.identity.executablePath)) {
            $structureMissing = $true
            $reasons.Add($pair.name + ' identity incomplete')
        }
    }
    if ($null -ne $ReadyIdentity -and $null -ne $LaunchIdentity -and $null -ne $PostIdentity) {
        $identityList = @($ReadyIdentity, $LaunchIdentity, $PostIdentity)
        foreach ($identity in $identityList) {
            if ([int]$identity.pid -ne [int]$identityList[0].pid -or [string]$identity.processStartTimeUtc -ne [string]$identityList[0].processStartTimeUtc -or [string]$identity.executablePath -ne [string]$identityList[0].executablePath) {
                $identityMismatch = $true
                $reasons.Add('identity differs across ready/launch/post')
                break
            }
        }
        if ($null -ne $Ready -and [int]$identityList[0].pid -ne [int]$Ready.pid) { $identityMismatch = $true; $reasons.Add('identity pid differs from ready') }
    }
    $readyTicks = if ($null -ne $Ready) { ConvertTo-Sec215UtcTicks $Ready.at } else { $null }
    $startTicks = ConvertTo-Sec215UtcTicks $ActionStartUtc
    $endTicks = ConvertTo-Sec215UtcTicks $ActionEndUtc
    $engineStartTicks = ConvertTo-Sec215UtcTicks $EngineStartedAt
    $engineEndTicks = ConvertTo-Sec215UtcTicks $EngineCompletedAt
    if ($null -eq $readyTicks) { $structureMissing = $true; $reasons.Add('ready time missing') }
    if ($null -eq $startTicks) { $structureMissing = $true; $reasons.Add('action start time missing') }
    if ($null -eq $endTicks) { $structureMissing = $true; $reasons.Add('action end time missing') }
    if ($null -eq $engineStartTicks) { $structureMissing = $true; $reasons.Add('engine action start time missing') }
    if ($null -eq $engineEndTicks) { $structureMissing = $true; $reasons.Add('engine action completion time missing') }
    if ($null -ne $readyTicks -and $null -ne $startTicks -and [int64]$startTicks -lt [int64]$readyTicks) { $timeInvalid = $true; $reasons.Add('action start precedes ready') }
    if ($null -ne $startTicks -and $null -ne $endTicks -and [int64]$endTicks -lt [int64]$startTicks) { $timeInvalid = $true; $reasons.Add('action end precedes start') }
    if ($null -ne $engineStartTicks -and $null -ne $engineEndTicks -and [int64]$engineEndTicks -lt [int64]$engineStartTicks) { $timeInvalid = $true; $reasons.Add('engine action completion precedes start') }
    if ($null -ne $startTicks -and $null -ne $engineStartTicks -and [int64]$startTicks -gt [int64]$engineStartTicks) { $timeInvalid = $true; $reasons.Add('parent start after actual action start') }
    if ($null -ne $endTicks -and $null -ne $engineEndTicks -and [int64]$endTicks -lt [int64]$engineEndTicks) { $timeInvalid = $true; $reasons.Add('parent end before actual action completion') }
    $evidence = @($FocusEvidence)
    if ($evidence.Count -eq 0) { $structureMissing = $true; $reasons.Add('focus evidence missing') }
    $previousFocusTicks = $null
    foreach ($record in $evidence) {
        if ($null -eq $record.hwnd -or [int64]$record.hwnd -le 0) { $structureMissing = $true; $reasons.Add('focus hwnd missing') }
        elseif ($null -ne $Ready -and [int64]$Ready.hwnd -gt 0 -and [int64]$record.hwnd -ne [int64]$Ready.hwnd) { $identityMismatch = $true; $reasons.Add('focus evidence hwnd differs from ready') }
        $recordTicks = ConvertTo-Sec215UtcTicks $record.at
        if ($null -eq $recordTicks) { $structureMissing = $true; $reasons.Add('focus time missing') }
        else {
            if ($null -ne $engineStartTicks -and [int64]$recordTicks -lt [int64]$engineStartTicks) { $timeInvalid = $true; $reasons.Add('focus time precedes actual action start') }
            if ($null -ne $engineEndTicks -and [int64]$recordTicks -gt [int64]$engineEndTicks) { $timeInvalid = $true; $reasons.Add('focus time after actual action completion') }
            if ($null -ne $startTicks -and [int64]$recordTicks -lt [int64]$startTicks) { $timeInvalid = $true; $reasons.Add('focus time precedes parent start') }
            if ($null -ne $endTicks -and [int64]$recordTicks -gt [int64]$endTicks) { $timeInvalid = $true; $reasons.Add('focus time after parent end') }
            if ($null -ne $previousFocusTicks -and [int64]$recordTicks -lt [int64]$previousFocusTicks) { $timeInvalid = $true; $reasons.Add('focus time order reversed') }
            $previousFocusTicks = $recordTicks
        }
        if ($record.foreground -isnot [bool]) { $structureMissing = $true; $reasons.Add('focus foreground is not boolean') }
    }
    $classification = 'refused-and-held'
    if ($timeInvalid) { $classification = 'time-order-invalid' }
    elseif ($identityMismatch) { $classification = 'identity-mismatch' }
    elseif ($structureMissing) { $classification = 'evidence-incomplete' }
    elseif (@($evidence | Where-Object { $_.foreground -eq $true }).Count -gt 0) { $classification = 'initially-refused-then-activated' }
    $ok = ($classification -eq 'refused-and-held')
    return [ordered]@{ ok = $ok; classification = $classification; reasons = @($reasons.ToArray()); focusRecords = $evidence.Count }
}

# Structured failure record of the guard-negative child. Uses the live per-case state so a
# late exception keeps already entered cases (unknown fields stay null); an early focus
# failure legitimately records zero entered cases.
function New-Sec215ActionGuardFailureRecord {
    param([string]$FirstCause, [string]$Stage, $Target, $Decoy, $CaseState = @{}, [int]$EnteredCases = 0, $Results = @(), $Evidence = @(), $InitialReadiness = $null)
    $names = @('keys', 'text', 'click', 'click-point', 'keys-preempted', 'text-preempted', 'click-occluded')
    $perCase = @()
    foreach ($name in $names) {
        $entry = $null
        if ($null -ne $CaseState -and $CaseState.Contains($name)) { $entry = $CaseState[$name] }
        if ($null -ne $entry) { $perCase += $entry }
        else {
            $perCase += [ordered]@{ name = $name; entered = $false; threw = $null; sendAttemptDelta = $null; sendSuccessDelta = $null; unreleasedKeyCount = $null; unreleasedMouseCount = $null }
        }
    }
    return [ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        pass = $false
        firstCause = $FirstCause
        stage = $Stage
        expectedCases = 7
        enteredCases = $EnteredCases
        target = $Target
        decoy = $Decoy
        results = @($Results)
        perCase = @($perCase)
        evidence = @($Evidence)
        initialReadiness = $InitialReadiness
        stageChecks = [ordered]@{}
        attributionChecks = [ordered]@{}
        preemptorChecks = [ordered]@{}
        nativeCounts = [ordered]@{ known = $false; attempted = $null; succeeded = $null; releasedKeys = $null; releasedMouse = $null }
    }
}

function Get-Sec215ActionInitialIdentityReasons {
    param($ExpectedIdentity, [int]$ObservedProcessId = 0, $ObservedProcessStartTimeUtc = $null, [string]$ObservedExecutablePath = '')
    $reasons = New-Object System.Collections.Generic.List[string]
    if ($null -eq $ExpectedIdentity) { $reasons.Add('identity-unavailable'); return @($reasons.ToArray()) }
    if ([int]$ExpectedIdentity.pid -le 0) { $reasons.Add('identity-pid-missing'); return @($reasons.ToArray()) }
    if ($ObservedProcessId -le 0) { $reasons.Add('window-process-unavailable'); return @($reasons.ToArray()) }
    if ([int]$ObservedProcessId -ne [int]$ExpectedIdentity.pid) { $reasons.Add('identity-mismatch'); return @($reasons.ToArray()) }
    # The registered identity may arrive as a DateTime after the parent WriteJson / child
    # ReadJson round trip. Compare exact UTC ticks instead of culture-formatted strings so a
    # legitimate process is not rejected, a one-tick substitution still is, and either side
    # missing a parseable creation UTC is refused before the negative cases start.
    $expectedTicks = ConvertTo-Sec215UtcTicks $ExpectedIdentity.processStartTimeUtc
    $observedTicks = ConvertTo-Sec215UtcTicks $ObservedProcessStartTimeUtc
    $changed = $false
    if ($null -eq $expectedTicks -or $null -eq $observedTicks) {
        $reasons.Add('identity-creation-time-unavailable')
    } elseif ([int64]$expectedTicks -ne [int64]$observedTicks) {
        $changed = $true
    }
    $expectedPath = [string]$ExpectedIdentity.executablePath
    $observedPath = [string]$ObservedExecutablePath
    if ([string]::IsNullOrWhiteSpace($expectedPath) -or [string]::IsNullOrWhiteSpace($observedPath)) {
        $reasons.Add('identity-executable-path-unavailable')
    } elseif ($expectedPath -ne $observedPath) {
        $changed = $true
    }
    if ($changed) { $reasons.Add('identity-changed') }
    return @($reasons.ToArray())
}

function Get-Sec215ActionInitialReadinessReasons {
    param($Foreground, $Focused, [int64]$ExpectedHwnd = 0, [int]$ExpectedPid = 0, $ExpectedIdentity, [int]$ObservedProcessId = 0, $ObservedProcessStartTimeUtc = $null, [string]$ObservedExecutablePath = '')
    $identityReasons = @(Get-Sec215ActionInitialIdentityReasons -ExpectedIdentity $ExpectedIdentity -ObservedProcessId $ObservedProcessId -ObservedProcessStartTimeUtc $ObservedProcessStartTimeUtc -ObservedExecutablePath $ObservedExecutablePath)
    return @(Get-Sec215ActionStrictFocusReasons -Foreground $Foreground -Focused $Focused -ExpectedHwnd $ExpectedHwnd -ExpectedPid $ExpectedPid -IdentityReasons $identityReasons)
}

function Get-Sec215ActionFocusGuardReasons {    param(
        $Foreground,
        $Focused,
        [int64]$ExpectedWindowHwnd = 0,
        [int]$ExpectedWindowPid = 0,
        [int]$ExpectedProcessId = 0,
        [string]$ExpectedFocusAutomationId = '',
        [bool]$RequireOwnedFocus = $false
    )
    $reasons = New-Object System.Collections.Generic.List[string]
    if ($ExpectedProcessId -gt 0) {
        if ([int]$Foreground.processId -ne $ExpectedProcessId) {
            $reasons.Add('foreground pid ' + $Foreground.processId + ' != expected ' + $ExpectedProcessId)
        }
    } elseif ($ExpectedWindowHwnd -ne 0) {
        if ([int64]$Foreground.hwnd -ne $ExpectedWindowHwnd) {
            $reasons.Add('foreground hwnd ' + $Foreground.hwnd + ' != expected ' + $ExpectedWindowHwnd)
        }
        if ([int]$Foreground.processId -ne $ExpectedWindowPid) {
            $reasons.Add('foreground pid ' + $Foreground.processId + ' != window pid ' + $ExpectedWindowPid)
        }
    } else {
        $reasons.Add('no expected window/process')
    }
    if (-not [string]::IsNullOrWhiteSpace($ExpectedFocusAutomationId)) {
        if ($null -eq $Focused) {
            $reasons.Add('focused element unavailable')
        } elseif ([string]$Focused.automationId -ne $ExpectedFocusAutomationId) {
            $reasons.Add('focused automationId ' + [string]$Focused.automationId + ' != expected ' + $ExpectedFocusAutomationId)
        }
    }
    # A foreign focused element means input would land outside the registered target even
    # when the foreground window is correct. It is a protection-path stop before sending.
    $expectedFocusPid = if ($ExpectedWindowPid -ne 0) { $ExpectedWindowPid } else { $ExpectedProcessId }
    if ($RequireOwnedFocus -and $expectedFocusPid -gt 0) {
        # Strict synthetic mode treats unknown focus as a first-cause refusal.
        if ($null -eq $Focused) {
            $reasons.Add('focused element unavailable')
        } elseif ([int]$Focused.processId -le 0) {
            $reasons.Add('focused pid unavailable')
        } elseif ([int]$Focused.processId -ne $expectedFocusPid) {
            $reasons.Add('focused pid ' + [int]$Focused.processId + ' != expected ' + $expectedFocusPid)
        }
    } elseif ($null -ne $Focused -and $expectedFocusPid -gt 0 -and [int]$Focused.processId -gt 0 -and [int]$Focused.processId -ne $expectedFocusPid) {
        $reasons.Add('focused pid ' + [int]$Focused.processId + ' != expected ' + $expectedFocusPid)
    }
    return @($reasons.ToArray())
}

function Assert-Sec215ActionInputGuard {
    param(
        $Window,
        [int]$ExpectedProcessId = 0,
        [string]$ExpectedFocusAutomationId = '',
        [string]$Stage = 'input',
        $HitTest = $null,
        [bool]$RequireHitTest = $false
    )
    $foreground = Get-Sec215ActionForegroundInfo
    $focused = Get-Sec215ActionFocusedElement
    $expectedWindowHwnd = [int64]0
    $expectedWindowPid = 0
    if ($null -ne $Window) {
        $expectedWindowHwnd = [int64](Get-Sec215ActionWindowHandle $Window)
        $expectedWindowPid = [int]$Window.Current.ProcessId
    }
    $reasons = New-Object System.Collections.Generic.List[string]
    foreach ($reason in @(Get-Sec215ActionFocusGuardReasons -Foreground $foreground -Focused $focused -ExpectedWindowHwnd $expectedWindowHwnd -ExpectedWindowPid $expectedWindowPid -ExpectedProcessId $ExpectedProcessId -ExpectedFocusAutomationId $ExpectedFocusAutomationId -RequireOwnedFocus ([bool]$script:Sec215ActionFocusOwnershipRequired))) {
        $reasons.Add([string]$reason)
    }
    $identityOk = $true
    $targetPid = if ($expectedWindowPid -ne 0) { $expectedWindowPid } else { $ExpectedProcessId }
    if ($null -eq $script:Sec215ActionExpectedIdentity) {
        if ($targetPid -gt 0 -or $null -ne $Window) {
            $identityOk = $false
            $reasons.Add('process identity unavailable')
        }
    } elseif ($targetPid -gt 0 -and [int]$script:Sec215ActionExpectedIdentity.pid -ne $targetPid) {
        $identityOk = $false
        $reasons.Add('expected identity pid ' + [int]$script:Sec215ActionExpectedIdentity.pid + ' != target ' + $targetPid)
    } elseif ($targetPid -gt 0) {
        try {
            $currentProcess = Get-Process -Id $targetPid -ErrorAction Stop
            $currentStart = $currentProcess.StartTime.ToUniversalTime().ToString('o')
            $currentPath = [string]$currentProcess.Path
            if ($currentStart -ne [string]$script:Sec215ActionExpectedIdentity.processStartTimeUtc -or $currentPath -ne [string]$script:Sec215ActionExpectedIdentity.executablePath) {
                $identityOk = $false
                $reasons.Add('process identity changed for pid ' + $targetPid)
            }
        } catch {
            $identityOk = $false
            $reasons.Add('process identity unavailable for pid ' + $targetPid)
        }
    }
    $hitTestOk = $true
    if ($RequireHitTest) {
        if ($null -eq $HitTest -or [int64]$HitTest.rootHwnd -eq 0) {
            $hitTestOk = $false
            $reasons.Add('hit test unavailable')
        } else {
            if ($expectedWindowHwnd -ne 0 -and [int64]$HitTest.rootHwnd -ne $expectedWindowHwnd) {
                $hitTestOk = $false
                $reasons.Add('hit test root hwnd ' + $HitTest.rootHwnd + ' != expected ' + $expectedWindowHwnd)
            }
            if ($ExpectedProcessId -gt 0 -and [int]$HitTest.processId -ne $ExpectedProcessId) {
                $hitTestOk = $false
                $reasons.Add('hit test pid ' + $HitTest.processId + ' != expected ' + $ExpectedProcessId)
            } elseif ($expectedWindowPid -ne 0 -and [int]$HitTest.processId -ne $expectedWindowPid) {
                $hitTestOk = $false
                $reasons.Add('hit test pid ' + $HitTest.processId + ' != window pid ' + $expectedWindowPid)
            }
        }
    }
    $ok = ($reasons.Count -eq 0)
    $record = [ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        stage = $Stage
        ok = $ok
        mode = if ($ExpectedProcessId -gt 0) { 'process' } else { 'window' }
        expectedWindowHwnd = $expectedWindowHwnd
        expectedWindowPid = $expectedWindowPid
        expectedProcessId = $ExpectedProcessId
        expectedFocusAutomationId = $ExpectedFocusAutomationId
        foregroundHwnd = [int64]$foreground.hwnd
        foregroundPid = [int]$foreground.processId
        foregroundTitle = [string]$foreground.title
        focusedAutomationId = if ($focused) { [string]$focused.automationId } else { $null }
        focusedName = if ($focused) { [string]$focused.name } else { $null }
        focusedPid = if ($focused) { [int]$focused.processId } else { $null }
        expectedProcessStartTimeUtc = if ($script:Sec215ActionExpectedIdentity) { [string]$script:Sec215ActionExpectedIdentity.processStartTimeUtc } else { $null }
        expectedExecutablePath = if ($script:Sec215ActionExpectedIdentity) { [string]$script:Sec215ActionExpectedIdentity.executablePath } else { $null }
        identityOk = $identityOk
        hitTest = $HitTest
        hitTestOk = $hitTestOk
        requireHitTest = [bool]$RequireHitTest
        reasons = @($reasons.ToArray())
    }
    $script:Sec215ActionInputEvidence.Add($record)
    if (-not $ok) {
        throw ('input guard failed (' + $Stage + '): ' + ($reasons -join '; '))
    }
    return $record
}

function Focus-Sec215ActionWindow {
    param($Window)
    if ($null -eq $Window) { return $false }
    $handle = Get-Sec215ActionWindowHandle $Window
    if ($handle -eq [IntPtr]::Zero) { return $false }
    if ($script:Sec215ActionFocusOwnershipRequired) {
        # Strict synthetic path: observe only. Verify the registered owner identity and that
        # this exact owner is already foreground with owned focus. Never call
        # SetForegroundWindowHard/AttachThreadInput and never retry.
        $expectedPid = [int]$Window.Current.ProcessId
        $identityReasons = @()
        $observedStart = ''
        $observedPath = ''
        try {
            $p = Get-Process -Id $expectedPid -ErrorAction Stop
            $observedStart = $p.StartTime.ToUniversalTime().ToString('o')
            $observedPath = [string]$p.Path
        } catch {}
        $identityReasons = @(Get-Sec215ActionProcessIdentityReasons -ExpectedIdentity $script:Sec215ActionExpectedIdentity -ObservedProcessId $expectedPid -ObservedProcessStartTimeUtc $observedStart -ObservedExecutablePath $observedPath)
        $currentForeground = Get-Sec215ActionForegroundInfo
        $currentFocused = Get-Sec215ActionFocusedElement
        $reasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $currentForeground -Focused $currentFocused -ExpectedHwnd ([int64]$handle) -ExpectedPid $expectedPid -IdentityReasons $identityReasons)
        if ($reasons.Count -gt 0) {
            $script:Sec215ActionFocusAttempts.Add([ordered]@{
                at = Get-Sec215UtcNow; hwnd = [int64]$handle; attempt = 0; setResult = $null; foreground = $false
                result = 'strict-observe-only'; expectedPid = $expectedPid; expectedHwnd = [int64]$handle
                foregroundHwnd = [int64]$currentForeground.hwnd; foregroundPid = [int]$currentForeground.processId
                foregroundTitle = [string]$currentForeground.title
                focusedPid = if ($null -ne $currentFocused) { [int]$currentFocused.processId } else { $null }
                focusedAutomationId = if ($null -ne $currentFocused) { [string]$currentFocused.automationId } else { $null }
                reasons = @($reasons)
            })
            return $false
        }
        $script:Sec215ActionFocusAttempts.Add([ordered]@{ at = Get-Sec215UtcNow; hwnd = [int64]$handle; attempt = 0; setResult = $null; foreground = $true; result = 'already-foreground-verified' })
        return $true
    }
    if ([Sec215ActionNative]::GetForegroundWindow() -eq $handle) {
        $script:Sec215ActionFocusAttempts.Add([ordered]@{ at = Get-Sec215UtcNow; hwnd = [int64]$handle; attempt = 0; setResult = $null; foreground = $true; result = 'already-foreground' })
        return $true
    }
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        $setResult = [bool][Sec215ActionNative]::SetForegroundWindowHard($handle)
        $isForeground = ([Sec215ActionNative]::GetForegroundWindow() -eq $handle)
        $script:Sec215ActionFocusAttempts.Add([ordered]@{ at = Get-Sec215UtcNow; hwnd = [int64]$handle; attempt = $attempt; setResult = $setResult; foreground = $isForeground; result = if ($isForeground) { 'foreground' } else { 'not-foreground' } })
        if ($isForeground) { return $true }
        Start-Sleep -Milliseconds 50
    }
    return $false
}

function Get-Sec215ActionElementByAutomationId {
    param($Root, [string]$AutomationId)
    if ($null -eq $Root -or [string]::IsNullOrWhiteSpace($AutomationId)) { return $null }
    $condition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::AutomationIdProperty, $AutomationId)
    return $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $condition)
}

function Get-Sec215ActionControlType {
    param([string]$Name)
    switch ($Name) {
        'Button' { return [System.Windows.Automation.ControlType]::Button }
        'CheckBox' { return [System.Windows.Automation.ControlType]::CheckBox }
        'ComboBox' { return [System.Windows.Automation.ControlType]::ComboBox }
        'Edit' { return [System.Windows.Automation.ControlType]::Edit }
        'Menu' { return [System.Windows.Automation.ControlType]::Menu }
        'MenuItem' { return [System.Windows.Automation.ControlType]::MenuItem }
        'Pane' { return [System.Windows.Automation.ControlType]::Pane }
        'Text' { return [System.Windows.Automation.ControlType]::Text }
        'Tree' { return [System.Windows.Automation.ControlType]::Tree }
        'TreeItem' { return [System.Windows.Automation.ControlType]::TreeItem }
        'Window' { return [System.Windows.Automation.ControlType]::Window }
        default { return $null }
    }
}

function Get-Sec215ActionElementByName {
    param($Root, [string]$Name, [string]$ControlType = '')
    if ($null -eq $Root -or [string]::IsNullOrWhiteSpace($Name)) { return $null }
    $nameCondition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, $Name)
    if ([string]::IsNullOrWhiteSpace($ControlType)) {
        return $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $nameCondition)
    }
    $types = @($ControlType -split '\|' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    $typeConditions = @()
    foreach ($typeName in $types) {
        $type = Get-Sec215ActionControlType $typeName
        if ($null -ne $type) {
            $typeConditions += New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, $type)
        }
    }
    if ($typeConditions.Count -eq 0) { return $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $nameCondition) }
    if ($typeConditions.Count -eq 1) {
        $and = New-Object System.Windows.Automation.AndCondition([System.Windows.Automation.Condition[]]@($nameCondition, $typeConditions[0]))
    } else {
        $or = New-Object System.Windows.Automation.OrCondition([System.Windows.Automation.Condition[]]$typeConditions)
        $and = New-Object System.Windows.Automation.AndCondition([System.Windows.Automation.Condition[]]@($nameCondition, $or))
    }
    return $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $and)
}

function Get-Sec215ActionElementByNameContains {
    param($Root, [string]$Text, [string]$ControlType = '')
    if ($null -eq $Root -or [string]::IsNullOrWhiteSpace($Text)) { return $null }
    $all = $Root.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
    foreach ($element in $all) {
        $name = [string]$element.Current.Name
        if ($name.IndexOf($Text, [StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
        if ($ControlType) {
            $typeName = ([string]$element.Current.ControlType.ProgrammaticName).Replace('ControlType.', '')
            $allowed = @($ControlType -split '\|' | ForEach-Object { $_.Trim() })
            if ($allowed -notcontains $typeName) { continue }
        }
        return $element
    }
    return $null
}

function Get-Sec215ActionScope {
    param($Window, $Locator)
    if ($null -eq $Window) { return $null }
    $scope = [string]$Locator.scope
    switch ($scope) {
        'window' { return $Window }
        'page' {
            $pageId = [string]$Locator.scopeAutomationId
            if ([string]::IsNullOrWhiteSpace($pageId)) { return $null }
            return Get-Sec215ActionElementByAutomationId $Window $pageId
        }
        'dialog' {
            $dialogName = [string]$Locator.dialogName
            return Get-Sec215ActionTopWindow -ProcessId ([int]$Window.Current.ProcessId) -ExactName $dialogName
        }
        'tree' {
            $treeName = [string]$Locator.treeName
            return Get-Sec215ActionElementByName $Window $treeName 'Tree'
        }
        default { return $Window }
    }
}

function Get-Sec215ActionTreeItems {
    param($Tree)
    if ($null -eq $Tree) { return @() }
    $condition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::TreeItem)
    return @($Tree.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition))
}

function Get-Sec215ActionTreeItemByPath {
    param($Root, [string]$TreeName, [string[]]$Path)
    if ($null -eq $Root -or $Path.Count -eq 0) { return $null }
    $tree = Get-Sec215ActionElementByName $Root $TreeName 'Tree'
    if ($null -eq $tree) { return $null }
    $items = Get-Sec215ActionTreeItems $tree
    $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
    foreach ($item in $items) {
        if ([string]$item.Current.Name -ne $Path[$Path.Count - 1]) { continue }
        $names = New-Object System.Collections.Generic.List[string]
        $cursor = $item
        while ($null -ne $cursor -and [string]$cursor.Current.ControlType.ProgrammaticName -ne 'ControlType.Tree') {
            $names.Insert(0, [string]$cursor.Current.Name)
            $cursor = $walker.GetParent($cursor)
        }
        if ($names.Count -eq $Path.Count) {
            $match = $true
            for ($i = 0; $i -lt $Path.Count; $i++) {
                if ($names[$i] -ne $Path[$i]) { $match = $false; break }
            }
            if ($match) { return $item }
        }
    }
    return $null
}

function Find-Sec215ActionElement {
    param($Window, $Locator, [hashtable]$Trace = @{})
    if ($null -eq $Window -or $null -eq $Locator) { return $null }
    $kind = [string]$Locator.kind
    if ($kind -eq 'window') { return $Window }
    if ($kind -eq 'treeItem') {
        $path = @($Locator.path | ForEach-Object { [string]$_ })
        $item = Get-Sec215ActionTreeItemByPath $Window ([string]$Locator.treeName) $path
        $Trace['selector'] = if ($item) { 'tree-path:' + ($path -join '/') } else { 'tree-path-miss' }
        return $item
    }
    $scope = Get-Sec215ActionScope $Window $Locator
    if ($null -eq $scope) { $Trace['selector'] = 'scope-miss'; return $null }
    $automationId = [string]$Locator.automationId
    if ($automationId) {
        $element = Get-Sec215ActionElementByAutomationId $scope $automationId
        if ($null -ne $element) { $Trace['selector'] = 'automationId:' + $automationId; return $element }
    }
    $name = [string]$Locator.name
    $controlType = [string]$Locator.controlType
    if ($name) {
        $element = Get-Sec215ActionElementByName $scope $name $controlType
        if ($null -ne $element) { $Trace['selector'] = 'name:' + $name; return $element }
    }
    $nameContains = [string]$Locator.nameContains
    if ($nameContains) {
        $element = Get-Sec215ActionElementByNameContains $scope $nameContains $controlType
        if ($null -ne $element) { $Trace['selector'] = 'nameContains:' + $nameContains; return $element }
    }
    $Trace['selector'] = 'miss'
    return $null
}

function Get-Sec215ActionElementSnapshot {
    param($Element)
    if ($null -eq $Element) { return $null }
    $current = $Element.Current
    $value = $null
    try {
        $valuePattern = [System.Windows.Automation.ValuePattern]$Element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
        if ($null -ne $valuePattern) { $value = [string]$valuePattern.Current.Value }
    } catch {}
    $toggleState = $null
    try {
        $togglePattern = [System.Windows.Automation.TogglePattern]$Element.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
        if ($null -ne $togglePattern) { $toggleState = [string]$togglePattern.Current.ToggleState }
    } catch {}
    $expandState = $null
    try {
        $expandPattern = [System.Windows.Automation.ExpandCollapsePattern]$Element.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
        if ($null -ne $expandPattern) { $expandState = [string]$expandPattern.Current.ExpandCollapseState }
    } catch {}
    $rect = $current.BoundingRectangle
    return [ordered]@{
        automationId = [string]$current.AutomationId
        name = [string]$current.Name
        controlType = ([string]$current.ControlType.ProgrammaticName).Replace('ControlType.', '')
        className = [string]$current.ClassName
        processId = [int]$current.ProcessId
        isEnabled = [bool]$current.IsEnabled
        isOffscreen = [bool]$current.IsOffscreen
        value = $value
        toggleState = $toggleState
        expandState = $expandState
        boundingRectangle = [ordered]@{ x = [int]$rect.X; y = [int]$rect.Y; width = [int]$rect.Width; height = [int]$rect.Height }
    }
}

function Get-Sec215ActionFocusedElement {
    Initialize-Sec215ActionUia
    $focused = [System.Windows.Automation.AutomationElement]::FocusedElement
    if ($null -eq $focused) { return $null }
    return Get-Sec215ActionElementSnapshot $focused
}

function Set-Sec215ActionElementValue {
    param($Element, [string]$Value)
    if ($null -eq $Element) { return 'missing' }
    try {
        $pattern = [System.Windows.Automation.ValuePattern]$Element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
        if ($null -eq $pattern -or $pattern.Current.IsReadOnly) { return 'value-pattern-unavailable' }
        $pattern.SetValue($Value)
        return 'value-pattern'
    } catch {
        return 'value-pattern-failed'
    }
}

function Invoke-Sec215ActionElement {
    param($Element)
    if ($null -eq $Element) { return 'missing' }
    try {
        $pattern = [System.Windows.Automation.InvokePattern]$Element.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
        if ($null -ne $pattern) { $pattern.Invoke(); return 'uia-invoke' }
    } catch {}
    try {
        $legacy = [System.Windows.Automation.LegacyIAccessiblePattern]$Element.GetCurrentPattern([System.Windows.Automation.LegacyIAccessiblePattern]::Pattern)
        if ($null -ne $legacy) { $legacy.DoDefaultAction(); return 'msaa-default' }
    } catch {}
    return 'invoke-unavailable'
}

function Toggle-Sec215ActionElement {
    param($Element, [bool]$EnsureChecked = $true)
    if ($null -eq $Element) { return 'missing' }
    try {
        $pattern = [System.Windows.Automation.TogglePattern]$Element.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
        if ($null -ne $pattern) {
            $state = [string]$pattern.Current.ToggleState
            $isOn = ($state -eq 'On')
            if ($isOn -ne $EnsureChecked) { $pattern.Toggle() }
            return 'uia-toggle'
        }
    } catch {}
    return 'toggle-unavailable'
}

function Expand-Sec215ActionElement {
    param($Element)
    if ($null -eq $Element) { return 'missing' }
    try {
        $pattern = [System.Windows.Automation.ExpandCollapsePattern]$Element.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
        if ($null -ne $pattern) {
            if ([string]$pattern.Current.ExpandCollapseState -ne 'Expanded') { $pattern.Expand() }
            return 'uia-expand'
        }
    } catch {}
    return 'expand-unavailable'
}

function Send-Sec215ActionKeySequence {
    param(
        [string]$Keys,
        $Window = $null,
        [int]$ExpectedProcessId = 0,
        [string]$ExpectedFocusAutomationId = '',
        [string]$Stage = 'keys'
    )
    function Send-GuardedKeyEvent([int]$VirtualKey, [bool]$KeyUp, [string]$KeyStage, [bool]$CheckFocus = $true) {
        $focusId = if ($CheckFocus) { $ExpectedFocusAutomationId } else { '' }
        $null = Assert-Sec215ActionInputGuard -Window $Window -ExpectedProcessId $ExpectedProcessId -ExpectedFocusAutomationId $focusId -Stage $KeyStage
        if (-not $KeyUp) { Register-Sec215ActionPressedKey $VirtualKey $KeyStage }
        Add-Sec215ActionSendAttempt
        $sent = [Sec215ActionNative]::SendVirtualKey([uint16]$VirtualKey, $KeyUp)
        $ok = ($sent -eq 1)
        if ($ok) { Add-Sec215ActionSendSuccess }
        if ($KeyUp -and $ok) { [void](Unregister-Sec215ActionPressedKey $VirtualKey) }
        if ((-not $KeyUp) -and (-not $ok)) { [void](Unregister-Sec215ActionPressedKey $VirtualKey) }
        return $ok
    }
    function Add-ReleaseBypassEvidence([int]$VirtualKey, [string]$KeyStage) {
        $foreground = Get-Sec215ActionForegroundInfo
        $focused = Get-Sec215ActionFocusedElement
        $script:Sec215ActionInputEvidence.Add([ordered]@{
            schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($KeyStage + '.release-bypass'); ok = $true
            mode = 'safety-release'; expectedWindowHwnd = [int64]0; expectedWindowPid = 0; expectedProcessId = 0
            expectedFocusAutomationId = ''; foregroundHwnd = [int64]$foreground.hwnd; foregroundPid = [int]$foreground.processId
            foregroundTitle = [string]$foreground.title; focusedAutomationId = if ($focused) { [string]$focused.automationId } else { $null }
            focusedName = if ($focused) { [string]$focused.name } else { $null }; focusedPid = if ($focused) { [int]$focused.processId } else { $null }
            reasons = @('foreground/focus guard unavailable during release; direct key-up attempted')
        })
    }
    function Send-SafetyKeyUp([int]$VirtualKey, [string]$KeyStage) {
        try {
            $null = Send-GuardedKeyEvent $VirtualKey $true $KeyStage $false
            return
        } catch {
            Add-ReleaseBypassEvidence $VirtualKey $KeyStage
            Add-Sec215ActionSendAttempt
            $sent = [Sec215ActionNative]::SendVirtualKey([uint16]$VirtualKey, $true)
            if ($sent -eq 1) { Add-Sec215ActionSendSuccess }
            if ($sent -eq 1) {
                [void](Unregister-Sec215ActionPressedKey $VirtualKey)
            } else {
                $foreground = Get-Sec215ActionForegroundInfo
                $script:Sec215ActionInputEvidence.Add([ordered]@{
                    schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($KeyStage + '.release-failed'); ok = $false
                    mode = 'safety-release'; expectedWindowHwnd = [int64]0; expectedWindowPid = 0; expectedProcessId = 0
                    expectedFocusAutomationId = ''; foregroundHwnd = [int64]$foreground.hwnd; foregroundPid = [int]$foreground.processId
                    foregroundTitle = [string]$foreground.title; focusedAutomationId = $null; focusedName = $null; focusedPid = $null
                    hitTest = $null; hitTestOk = $false
                    reasons = @('direct key-up failed; key remains registered')
                })
            }
        }
    }
    function Send-KeyWithRelease([int]$VirtualKey, [string]$KeyStage, [bool]$CheckFocusDown = $true) {
        $downOk = Send-GuardedKeyEvent $VirtualKey $false ($KeyStage + '.down') $CheckFocusDown
        if (-not $downOk) { return $false }
        $upOk = $false
        try {
            $upOk = Send-GuardedKeyEvent $VirtualKey $true ($KeyStage + '.up') $false
        } catch {
            Send-SafetyKeyUp $VirtualKey ($KeyStage + '.release')
            throw
        }
        if (-not $upOk) {
            Send-SafetyKeyUp $VirtualKey ($KeyStage + '.release')
        }
        return ($downOk -and $upOk)
    }
    switch ($Keys) {
        'Ctrl+A' {
            $ctrlDown = $false; $aDown = $false; $aUp = $false; $ctrlUp = $false
            try {
                $ctrlDown = Send-GuardedKeyEvent 0x11 $false ($Stage + '.ctrl.down')
                if ($ctrlDown) { $aDown = Send-GuardedKeyEvent 0x41 $false ($Stage + '.a.down') }
                if ($aDown) { $aUp = Send-GuardedKeyEvent 0x41 $true ($Stage + '.a.up') $false }
                if ($ctrlDown) { $ctrlUp = Send-GuardedKeyEvent 0x11 $true ($Stage + '.ctrl.up') $false }
                return ($ctrlDown -and $aDown -and $aUp -and $ctrlUp)
            } finally {
                if ($aDown -and -not $aUp) { Send-SafetyKeyUp 0x41 ($Stage + '.a.release') }
                if ($ctrlDown -and -not $ctrlUp) { Send-SafetyKeyUp 0x11 ($Stage + '.ctrl.release') }
            }
        }
        'Tab' { return (Send-KeyWithRelease 0x09 $Stage) }
        'Return' { return (Send-KeyWithRelease 0x0D $Stage) }
        'Escape' { return (Send-KeyWithRelease 0x1B $Stage) }
        default { return $false }
    }
}

function Send-Sec215ActionText {
    param(
        [string]$Text,
        $Window = $null,
        [int]$ExpectedProcessId = 0,
        [string]$ExpectedFocusAutomationId = '',
        [string]$Stage = 'text'
    )
    if ([string]::IsNullOrEmpty($Text)) { return $true }
    $index = 0
    foreach ($character in $Text.ToCharArray()) {
        $null = Assert-Sec215ActionInputGuard -Window $Window -ExpectedProcessId $ExpectedProcessId -ExpectedFocusAutomationId $ExpectedFocusAutomationId -Stage ($Stage + '.char' + $index)
        Add-Sec215ActionSendAttempt
        $sent = [Sec215ActionNative]::SendUnicodeText([string]$character)
        if ($sent -ne 2) { return $false }
        Add-Sec215ActionSendSuccess
        $index++
    }
    return $true
}

function Send-SafetyMouseUp {
    param([int]$X, [int]$Y, [bool]$Right, [string]$Stage, $Window, [int]$ExpectedProcessId = 0)
    $button = if ($Right) { 'right' } else { 'left' }
    $registered = @($script:Sec215ActionPressedMouse | Where-Object { [string]$_.button -eq $button }).Count -gt 0
    $foreground = Get-Sec215ActionForegroundInfo
    $expectedHwnd = if ($null -ne $Window) { [int64](Get-Sec215ActionWindowHandle $Window) } else { [int64]0 }
    $expectedPid = if ($null -ne $Window) { [int]$Window.Current.ProcessId } else { [int]$ExpectedProcessId }
    if (-not $registered) {
        $script:Sec215ActionInputEvidence.Add([ordered]@{
            schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($Stage + '.release-unowned'); ok = $false
            mode = 'safety-release-no-cursor-move'; requestedX = $X; requestedY = $Y; cursorMoved = $false
            expectedWindowHwnd = $expectedHwnd; expectedWindowPid = $expectedPid; expectedProcessId = $ExpectedProcessId
            foregroundHwnd = [int64]$foreground.hwnd; foregroundPid = [int]$foreground.processId; foregroundTitle = [string]$foreground.title
            reasons = @('no registered pressed button; safety release not sent')
        })
        return $false
    }
    Add-Sec215ActionSendAttempt
    $sent = [Sec215ActionNative]::MouseButtonCurrent($Right, $true)
    $ok = ($sent -eq 1)
    if ($ok) {
        Add-Sec215ActionSendSuccess
        [void](Unregister-Sec215ActionPressedMouse $button)
    }
    $script:Sec215ActionInputEvidence.Add([ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($Stage + '.release'); ok = $ok
        mode = 'safety-release-no-cursor-move'; requestedX = $X; requestedY = $Y; cursorMoved = $false
        expectedWindowHwnd = $expectedHwnd; expectedWindowPid = $expectedPid; expectedProcessId = $ExpectedProcessId
        foregroundHwnd = [int64]$foreground.hwnd; foregroundPid = [int]$foreground.processId; foregroundTitle = [string]$foreground.title
        sentReturn = [int]$sent
        reasons = @(if ($ok) { 'released registered button without moving cursor' } else { 'release send failed; button remains registered' })
    })
    return $ok
}

function Click-Sec215ActionElement {
    param(
        $Element,
        [ValidateSet('left', 'right')][string]$Button = 'left',
        $Window = $null,
        [int]$ExpectedProcessId = 0,
        [string]$Stage = 'click'
    )
    if ($null -eq $Element) { return $false }
    if ($Element.Current.IsOffscreen) { return $false }
    $owner = if ($null -ne $Window) { $Window } else { Get-Sec215ActionOwnerWindow $Element }
    if ($null -ne $owner -and [int]$Element.Current.ProcessId -ne [int]$owner.Current.ProcessId) {
        throw 'element owner pid mismatch'
    }
    if ($null -ne $owner) {
        if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before click' }
    }
    $rect = $Element.Current.BoundingRectangle
    if ($rect.Width -le 0 -or $rect.Height -le 0) { return $false }
    $x = [int]($rect.X + ($rect.Width / 2))
    $y = [int]($rect.Y + ($rect.Height / 2))
    $hit = Get-Sec215ActionHitTest $x $y
    $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedProcessId $ExpectedProcessId -Stage ($Stage + '.down') -HitTest $hit -RequireHitTest $true
    $downSent = $false
    $upSent = $false
    $downPoint = $null
    try {
        $downPoint = Move-Sec215ActionCursor -X $x -Y $y -Stage ($Stage + '.down') -Window $owner -ExpectedProcessId $ExpectedProcessId
        Add-Sec215ActionSendAttempt
        $downSent = ([Sec215ActionNative]::MouseButtonCurrent(($Button -eq 'right'), $false) -eq 1)
        if (-not $downSent) {
            $script:Sec215ActionInputEvidence.Add([ordered]@{
                schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($Stage + '.down-failed'); ok = $false
                mode = 'mouse-down-not-sent'; x = $downPoint.x; y = $downPoint.y
                reasons = @('mouse-down send returned 0; up not sent')
            })
            return $false
        }
        Add-Sec215ActionSendSuccess
        Register-Sec215ActionPressedMouse $Button ([int]$downPoint.x) ([int]$downPoint.y) ($Stage + '.down')
        $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedProcessId $ExpectedProcessId -Stage ($Stage + '.up.pre')
        $null = Move-Sec215ActionCursor -X ([int]$downPoint.x) -Y ([int]$downPoint.y) -Stage ($Stage + '.up') -Window $owner -ExpectedProcessId $ExpectedProcessId
        Add-Sec215ActionSendAttempt
        $upSent = ([Sec215ActionNative]::MouseButtonCurrent(($Button -eq 'right'), $true) -eq 1)
        if ($upSent) {
            Add-Sec215ActionSendSuccess
            [void](Unregister-Sec215ActionPressedMouse $Button)
        }
    } finally {
        if ($downSent -and -not $upSent) {
            $upSent = Send-SafetyMouseUp ([int]$downPoint.x) ([int]$downPoint.y) ($Button -eq 'right') $Stage $owner $ExpectedProcessId
        }
    }
    return ($downSent -and $upSent)
}

function Test-Sec215ActionMenuItemInPopup {
    param($Item)
    if ($null -eq $Item -or $Item.Current.IsOffscreen) { return $false }
    $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
    $cursor = $Item
    while ($null -ne $cursor) {
        $type = ([string]$cursor.Current.ControlType.ProgrammaticName).Replace('ControlType.', '')
        if ($type -eq 'MenuBar') { return $false }
        if ($type -eq 'Menu') { return $true }
        $cursor = $walker.GetParent($cursor)
    }
    return $false
}

function Click-Sec215ActionPoint {
    param(
        [int]$X,
        [int]$Y,
        $Window = $null,
        [int]$ExpectedProcessId = 0,
        [string]$Stage = 'click-point'
    )
    if ($null -ne $Window) {
        if (-not (Focus-Sec215ActionWindow $Window)) { throw 'focus failed before point click' }
    }
    $hit = Get-Sec215ActionHitTest $X $Y
    $null = Assert-Sec215ActionInputGuard -Window $Window -ExpectedProcessId $ExpectedProcessId -Stage ($Stage + '.down') -HitTest $hit -RequireHitTest $true
    $downSent = $false
    $upSent = $false
    $downPoint = $null
    try {
        $downPoint = Move-Sec215ActionCursor -X $X -Y $Y -Stage ($Stage + '.down') -Window $Window -ExpectedProcessId $ExpectedProcessId
        Add-Sec215ActionSendAttempt
        $downSent = ([Sec215ActionNative]::MouseButtonCurrent($false, $false) -eq 1)
        if (-not $downSent) {
            $script:Sec215ActionInputEvidence.Add([ordered]@{
                schemaVersion = 1; at = Get-Sec215UtcNow; stage = ($Stage + '.down-failed'); ok = $false
                mode = 'mouse-down-not-sent'; x = $downPoint.x; y = $downPoint.y
                reasons = @('mouse-down send returned 0; up not sent')
            })
            return $false
        }
        Add-Sec215ActionSendSuccess
        Register-Sec215ActionPressedMouse 'left' ([int]$downPoint.x) ([int]$downPoint.y) ($Stage + '.down')
        $null = Assert-Sec215ActionInputGuard -Window $Window -ExpectedProcessId $ExpectedProcessId -Stage ($Stage + '.up.pre')
        $null = Move-Sec215ActionCursor -X ([int]$downPoint.x) -Y ([int]$downPoint.y) -Stage ($Stage + '.up') -Window $Window -ExpectedProcessId $ExpectedProcessId
        Add-Sec215ActionSendAttempt
        $upSent = ([Sec215ActionNative]::MouseButtonCurrent($false, $true) -eq 1)
        if ($upSent) {
            Add-Sec215ActionSendSuccess
            [void](Unregister-Sec215ActionPressedMouse 'left')
        }
    } finally {
        if ($downSent -and -not $upSent) {
            $upSent = Send-SafetyMouseUp ([int]$downPoint.x) ([int]$downPoint.y) $false $Stage $Window $ExpectedProcessId
        }
    }
    return ($downSent -and $upSent)
}

function Get-Sec215ActionMenuItems {
    param($Window)
    if ($null -eq $Window) { return @() }
    $processId = [int]$Window.Current.ProcessId
    $condition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::MenuItem)
    $roots = New-Object System.Collections.Generic.List[object]
    $roots.Add($Window)
    foreach ($root in @([System.Windows.Automation.AutomationElement]::RootElement.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition))) {
        if ([int]$root.Current.ProcessId -eq $processId) { $roots.Add($root) }
    }
    $items = New-Object System.Collections.Generic.List[object]
    $seen = @{}
    foreach ($root in $roots) {
        foreach ($item in @($root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition))) {
            # Only popup menu items count; the title-bar system menu (MenuBar ancestor)
            # stays visible for the whole session and must not keep menu-gone false.
            if (-not (Test-Sec215ActionMenuItemInPopup $item)) { continue }
            try { $runtimeId = ($item.GetRuntimeId() -join '.'); if ($seen.ContainsKey($runtimeId)) { continue }; $seen[$runtimeId] = $true } catch {}
            $items.Add([ordered]@{ name = [string]$item.Current.Name; automationId = [string]$item.Current.AutomationId })
        }
    }
    return @($items.ToArray())
}

function Test-Sec215ActionMenuPresent {
    param($Window)
    $items = @(Get-Sec215ActionMenuItems $Window)
    if ($items.Count -gt 0) { return $true }
    # A Qt/WinForms popup may expose a visible Menu control without MenuItem children yet.
    $condition = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Menu)
    $roots = New-Object System.Collections.Generic.List[object]
    if ($null -ne $Window) { $roots.Add($Window) }
    $processId = if ($null -ne $Window) { [int]$Window.Current.ProcessId } else { 0 }
    foreach ($root in @([System.Windows.Automation.AutomationElement]::RootElement.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition))) {
        if ($processId -gt 0 -and [int]$root.Current.ProcessId -eq $processId) { $roots.Add($root) }
    }
    foreach ($root in $roots) {
        $menus = @($root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition))
        foreach ($menu in $menus) {
            if (-not $menu.Current.IsOffscreen) { return $true }
        }
    }
    return $false
}

function Wait-Sec215ActionCondition {
    param([scriptblock]$Condition, [int]$TimeoutMs = 5000, [int]$PollMs = 100)
    $deadline = (Get-Date).AddMilliseconds([Math]::Max(100, $TimeoutMs))
    while ($true) {
        $result = $false
        try { $result = [bool](& $Condition) } catch { $result = $false }
        if ($result) { return $true }
        if ((Get-Date) -ge $deadline) { return $false }
        Start-Sleep -Milliseconds ([Math]::Max(50, $PollMs))
    }
}

function Get-Sec215ActionProcessIdentityReasons {
    param($ExpectedIdentity, [int]$ObservedProcessId = 0, [string]$ObservedProcessStartTimeUtc = '', [string]$ObservedExecutablePath = '')
    $reasons = New-Object System.Collections.Generic.List[string]
    if ($null -eq $ExpectedIdentity) { $reasons.Add('identity-unavailable'); return @($reasons.ToArray()) }
    if ([int]$ExpectedIdentity.pid -le 0) { $reasons.Add('identity-pid-missing'); return @($reasons.ToArray()) }
    if ($ObservedProcessId -le 0) { $reasons.Add('window-process-unavailable'); return @($reasons.ToArray()) }
    if ([int]$ObservedProcessId -ne [int]$ExpectedIdentity.pid) { $reasons.Add('identity-mismatch'); return @($reasons.ToArray()) }
    if ([string]$ObservedProcessStartTimeUtc -ne [string]$ExpectedIdentity.processStartTimeUtc -or [string]$ObservedExecutablePath -ne [string]$ExpectedIdentity.executablePath) { $reasons.Add('identity-changed') }
    return @($reasons.ToArray())
}

function Get-Sec215ActionScreenshotIdentityReasons {
    param($ExpectedIdentity, [int]$ObservedProcessId = 0, [string]$ObservedProcessStartTimeUtc = '', [string]$ObservedExecutablePath = '')
    return @(Get-Sec215ActionProcessIdentityReasons -ExpectedIdentity $ExpectedIdentity -ObservedProcessId $ObservedProcessId -ObservedProcessStartTimeUtc $ObservedProcessStartTimeUtc -ObservedExecutablePath $ObservedExecutablePath)
}

function Get-Sec215ActionScreenshotSelectionReasons {
    param([int64]$RegisteredHwnd = 0, [int64]$ResolvedHwnd = 0)
    $reasons = New-Object System.Collections.Generic.List[string]
    if ($RegisteredHwnd -le 0) { $reasons.Add('screenshot-hwnd-unregistered'); return @($reasons.ToArray()) }
    if ($ResolvedHwnd -le 0) { $reasons.Add('window-handle-missing'); return @($reasons.ToArray()) }
    if ($RegisteredHwnd -ne $ResolvedHwnd) { $reasons.Add('screenshot-hwnd-mismatch') }
    return @($reasons.ToArray())
}

function Get-Sec215ActionStrictFocusReasons {
    param($Foreground, $Focused, [int64]$ExpectedHwnd = 0, [int]$ExpectedPid = 0, [string[]]$IdentityReasons = @())
    $reasons = New-Object System.Collections.Generic.List[string]
    foreach ($reason in @($IdentityReasons)) { if ($reason) { $reasons.Add([string]$reason) } }
    if ($ExpectedHwnd -le 0) { $reasons.Add('expected-hwnd-missing') }
    if ([int64]$Foreground.hwnd -ne $ExpectedHwnd) { $reasons.Add('foreground hwnd ' + $Foreground.hwnd + ' != owner ' + $ExpectedHwnd) }
    if ([int]$Foreground.processId -ne $ExpectedPid) { $reasons.Add('foreground pid ' + $Foreground.processId + ' != owner pid ' + $ExpectedPid) }
    if ($null -eq $Focused) {
        $reasons.Add('focused element unavailable')
    } elseif ([int]$Focused.processId -le 0) {
        $reasons.Add('focused pid unavailable')
    } elseif ([int]$Focused.processId -ne $ExpectedPid) {
        $reasons.Add('focused pid ' + [int]$Focused.processId + ' != owner pid ' + $ExpectedPid)
    }
    return @($reasons.ToArray())
}

function Save-Sec215ActionScreenshot {
    param([IntPtr]$Handle, [string]$Path, $ExpectedIdentity)
    $status = [ordered]@{
        schemaVersion = 1
        ok = $false
        reason = ''
        path = $Path
        handle = [int64]$Handle
        processId = 0
        expectedProcessId = if ($null -ne $ExpectedIdentity) { [int]$ExpectedIdentity.pid } else { 0 }
        identityOk = $false
        identityCheckedAfterCapture = $false
        bytes = 0
        width = 0
        height = 0
        capturedBy = ''
    }
    if ($Handle -eq [IntPtr]::Zero -or [string]::IsNullOrWhiteSpace($Path)) { $status.reason = 'window-handle-missing'; return $status }
    $processId = 0
    try { [void][Sec215ActionNative]::GetWindowThreadProcessId($Handle, [ref]$processId) } catch {}
    $status.processId = [int]$processId
    $observedStart = ''
    $observedPath = ''
    try {
        $before = Get-Process -Id ([int]$processId) -ErrorAction Stop
        $observedStart = $before.StartTime.ToUniversalTime().ToString('o')
        $observedPath = [string]$before.Path
    } catch {}
    $reasons = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $ExpectedIdentity -ObservedProcessId ([int]$processId) -ObservedProcessStartTimeUtc $observedStart -ObservedExecutablePath $observedPath)
    if ($reasons.Count -gt 0) { $status.reason = ($reasons -join '; '); return $status }
    Add-Type -AssemblyName System.Drawing.Common -ErrorAction Stop
    $rect = New-Object Sec215ActionNative+RECT
    if (-not [Sec215ActionNative]::GetWindowRect($Handle, [ref]$rect)) { $status.reason = 'window-rect-unavailable'; return $status }
    $width = $rect.Right - $rect.Left
    $height = $rect.Bottom - $rect.Top
    if ($width -le 0 -or $height -le 0) { $status.reason = 'window-size-unavailable'; return $status }
    $directory = Split-Path -Parent $Path
    if ($directory -and -not (Test-Path -LiteralPath $directory)) { New-Item -ItemType Directory -Force -Path $directory | Out-Null }
    $bitmap = New-Object System.Drawing.Bitmap($width, $height)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $printed = $false
    try {
        $hdc = $graphics.GetHdc()
        try { $printed = [bool][Sec215ActionNative]::PrintWindow($Handle, $hdc, 2) }
        finally { $graphics.ReleaseHdc($hdc) }
    } finally {
        $graphics.Dispose()
    }
    if (-not $printed) {
        # No desktop fallback: capture only the registered target HWND via PrintWindow.
        $bitmap.Dispose()
        $status.reason = 'printwindow-failed'
        return $status
    }
    # Re-verify the target identity after capture and before anything is written to disk.
    $afterProcessId = 0
    try { [void][Sec215ActionNative]::GetWindowThreadProcessId($Handle, [ref]$afterProcessId) } catch {}
    $afterStart = ''
    $afterPath = ''
    try {
        $after = Get-Process -Id ([int]$afterProcessId) -ErrorAction Stop
        $afterStart = $after.StartTime.ToUniversalTime().ToString('o')
        $afterPath = [string]$after.Path
    } catch {}
    $afterReasons = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $ExpectedIdentity -ObservedProcessId ([int]$afterProcessId) -ObservedProcessStartTimeUtc $afterStart -ObservedExecutablePath $afterPath)
    if ($afterReasons.Count -gt 0) {
        $bitmap.Dispose()
        $status.reason = 'identity-changed-after-capture: ' + ($afterReasons -join '; ')
        return $status
    }
    $status.identityCheckedAfterCapture = $true
    try {
        $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
        $status.width = $width
        $status.height = $height
    } finally {
        $bitmap.Dispose()
    }
    if (Test-Path -LiteralPath $Path) {
        $status.ok = $true
        $status.identityOk = $true
        $status.bytes = [int64](Get-Item -LiteralPath $Path).Length
        $status.capturedBy = 'printwindow'
    } else {
        $status.reason = 'save-failed'
    }
    return $status
}

function Read-Sec215ActionEventStatus {
    param([string]$RoundPath)
    $path = Join-Path $RoundPath 'event-query-status.json'
    $result = [ordered]@{
        available = $false; path = $path; error = $null; querySeq = $null; queryCompletedAt = $null;
        ageMs = $null; valid = $null; publishValid = $null; newEventsTotal = $null;
        lastGoodApplication = $null; lastGoodSystem = $null; pendingAttribution = $null
    }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { $result.error = 'no_status'; return $result }
    $stream = $null; $reader = $null
    try {
        $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        $reader = [IO.StreamReader]::new($stream, [Text.UTF8Encoding]::new($false), $false)
        $json = $reader.ReadToEnd() | ConvertFrom-Json -ErrorAction Stop
        $result.available = $true
        $result.querySeq = $json.querySeq
        $result.queryCompletedAt = [string]$json.queryCompletedAt
        if ($json.queryCompletedAt) {
            try { $result.ageMs = [Math]::Round(([DateTime]::UtcNow - ([datetimeoffset]$json.queryCompletedAt).UtcDateTime).TotalMilliseconds, 1) } catch {}
        }
        $result.valid = $json.valid
        $result.publishValid = $json.eventPublishValid
        $result.newEventsTotal = $json.newEventsTotal
        $result.lastGoodApplication = $json.lastGoodApplication
        $result.lastGoodSystem = $json.lastGoodSystem
        $result.pendingAttribution = $json.pendingAttribution
    } catch {
        $result.error = 'status_unreadable'
    } finally {
        if ($reader) { $reader.Dispose() }
        if ($stream) { $stream.Dispose() }
    }
    return $result
}

function Resolve-Sec215ActionPlaceholder {
    param([string]$Text, $Catalog)
    if ([string]::IsNullOrEmpty($Text)) { return $Text }
    $app = $Catalog.application
    $map = @{
        rawPath = [string]$app.rawPath
        rawPathNormalized = ([string]$app.rawPath).Replace('\', '/')
        dimX = [string]$app.dimensions.X
        dimY = [string]$app.dimensions.Y
        dimZ = [string]$app.dimensions.Z
        spacingX = [string]$app.spacing.X
        spacingY = [string]$app.spacing.Y
        spacingZ = [string]$app.spacing.Z
    }
    foreach ($key in $map.Keys) { $Text = $Text.Replace('${' + $key + '}', [string]$map[$key]) }
    return $Text
}

function Test-Sec215ActionSuccessCondition {
    param($Condition, $Window, $Catalog, [hashtable]$BeforeValues = @{}, [hashtable]$Context = @{})
    if ($null -eq $Condition) { return $false }
    $type = [string]$Condition.type
    switch ($type) {
        'foreground-window' {
            $handle = Get-Sec215ActionWindowHandle $Window
            return ([Sec215ActionNative]::GetForegroundWindow() -eq $handle)
        }
        'element-visible' {
            $element = Find-Sec215ActionElement $Window $Condition
            return ($null -ne $element -and -not $element.Current.IsOffscreen)
        }
        'dialog-visible' {
            $dialog = Get-Sec215ActionTopWindow -ProcessId ([int]$Window.Current.ProcessId) -ExactName ([string]$Condition.name)
            return ($null -ne $dialog)
        }
        'dialog-gone' {
            $dialog = Get-Sec215ActionTopWindow -ProcessId ([int]$Window.Current.ProcessId) -ExactName ([string]$Condition.name)
            return ($null -eq $dialog)
        }
        'element-value' {
            $element = Find-Sec215ActionElement $Window $Condition
            $snapshot = Get-Sec215ActionElementSnapshot $element
            $expected = Resolve-Sec215ActionPlaceholder ([string]$Condition.expected) $Catalog
            return ($null -ne $snapshot -and [string]$snapshot.value -eq $expected)
        }
        'element-value-normalized-path' {
            $element = Find-Sec215ActionElement $Window $Condition
            $snapshot = Get-Sec215ActionElementSnapshot $element
            $expected = (Resolve-Sec215ActionPlaceholder ([string]$Condition.expected) $Catalog).Replace('\', '/')
            if ($null -eq $snapshot) { return $false }
            return (([string]$snapshot.value).Replace('\', '/') -eq $expected)
        }
        'element-value-unchanged' {
            $id = [string]$Condition.automationId
            $element = Find-Sec215ActionElement $Window @{ kind = 'element'; scope = 'window'; automationId = $id }
            $snapshot = Get-Sec215ActionElementSnapshot $element
            if ($null -eq $snapshot -or -not $BeforeValues.ContainsKey($id)) { return $false }
            return ([string]$snapshot.value -eq [string]$BeforeValues[$id])
        }
        'element-enabled' {
            $element = Find-Sec215ActionElement $Window $Condition
            if ($null -eq $element) { return $false }
            return ([bool]$element.Current.IsEnabled -eq [bool]$Condition.expected)
        }
        'focused-element' {
            $focused = Get-Sec215ActionFocusedElement
            if ($null -eq $focused) { return $false }
            $expectedId = [string]$Condition.automationId
            if ($expectedId) { return ([string]$focused.automationId -eq $expectedId) }
            $expectedName = [string]$Condition.name
            return ($expectedName -and [string]$focused.name -eq $expectedName)
        }
        'tree-item-visible' {
            $path = @($Condition.path | ForEach-Object { [string]$_ })
            $item = Get-Sec215ActionTreeItemByPath $Window ([string]$Condition.treeName) $path
            return ($null -ne $item -and -not $item.Current.IsOffscreen)
        }
        'tree-item-expanded' {
            $path = @($Condition.path | ForEach-Object { [string]$_ })
            $item = Get-Sec215ActionTreeItemByPath $Window ([string]$Condition.treeName) $path
            if ($null -eq $item) { return $false }
            try {
                $pattern = [System.Windows.Automation.ExpandCollapsePattern]$item.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
                return ([string]$pattern.Current.ExpandCollapseState -eq 'Expanded')
            } catch { return $false }
        }
        'elements-visible' {
            $scope = Get-Sec215ActionScope $Window $Condition
            if ($null -eq $scope) { return $false }
            foreach ($name in @($Condition.names)) {
                $element = Get-Sec215ActionElementByName $scope ([string]$name)
                if ($null -eq $element -or $element.Current.IsOffscreen) { return $false }
            }
            return $true
        }
        'menu-opened' {
            $opened = [bool]$Context['MenuOpened']
            $items = @($Context['MenuItems'])
            if (-not $opened) { return $false }
            if ($Context['MenuUnverified'] -eq $true) { return $false }
            $pattern = [string]$Condition.keepPattern
            $keep = $false
            foreach ($item in $items) {
                if ([string]$item.name -match $pattern) { $keep = $true; break }
            }
            if ([bool]$Condition.keepItemAbsent -and $keep) { return $false }
            return $true
        }
        'menu-gone' {
            return (-not (Test-Sec215ActionMenuPresent $Window))
        }
        'surface-generation' {
            $groupPath = @($Condition.groupPath | ForEach-Object { [string]$_ })
            $group = Get-Sec215ActionTreeItemByPath $Window ([string]$Condition.treeName) $groupPath
            if ($null -eq $group) { return $false }
            $tree = Get-Sec215ActionElementByName $Window ([string]$Condition.treeName) 'Tree'
            $items = Get-Sec215ActionTreeItems $tree
            $formalNames = @()
            $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
            foreach ($item in $items) {
                if ([string]$item.Current.Name -notmatch '^表面[0-9]+$') { continue }
                $cursor = $walker.GetParent($item)
                $inside = $false
                while ($null -ne $cursor) {
                    if ([string]$cursor.Current.Name -eq $groupPath[$groupPath.Count - 1]) { $inside = $true; break }
                    $cursor = $walker.GetParent($cursor)
                }
                if ($inside) { $formalNames += [string]$item.Current.Name }
            }
            if ($formalNames -notcontains [string]$Condition.expectedNode) { return $false }
            if ($formalNames.Count -lt [int]$Condition.minimumFormalCount) { return $false }
            if ([bool]$Condition.surfaceRunEnabled) {
                $run = Find-Sec215ActionElement $Window @{ kind = 'element'; scope = 'page'; scopeAutomationId = 'prototypePage_surface'; automationId = 'surface-run' }
                if ($null -eq $run -or -not $run.Current.IsEnabled) { return $false }
            }
            return $true
        }
        'allOf' {
            foreach ($child in @($Condition.conditions)) {
                if (-not (Test-Sec215ActionSuccessCondition -Condition $child -Window $Window -Catalog $Catalog -BeforeValues $BeforeValues -Context $Context)) { return $false }
            }
            return $true
        }
        default { return $false }
    }
}

function New-Sec215ActionResult {
    param(
        [string]$IntentId,
        [int]$Seq,
        [bool]$Success,
        [string]$Operation,
        [string]$SelectorUsed,
        [string]$FallbackUsed,
        [bool]$InputSent,
        [bool]$StopRequired,
        [string]$ErrorText,
        [object]$Readback,
        [object]$StatusBefore,
        [object]$StatusAfter,
        [string]$Screenshot,
        [bool]$DryRun = $false
    )
    return [ordered]@{
        schemaVersion = 1
        intentId = $IntentId
        seq = $Seq
        startedAt = Get-Sec215UtcNow
        completedAt = Get-Sec215UtcNow
        success = $Success
        stopRequired = $StopRequired
        inputSent = $InputSent
        dryRun = $DryRun
        operation = $Operation
        selectorUsed = $SelectorUsed
        fallbackUsed = $FallbackUsed
        readback = $Readback
        eventStatusBefore = $StatusBefore
        eventStatusAfter = $StatusAfter
        screenshot = $Screenshot
        error = $ErrorText
    }
}
