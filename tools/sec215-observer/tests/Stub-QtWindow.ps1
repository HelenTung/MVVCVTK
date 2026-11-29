param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [int]$AutoCloseMs = 15000
)
$ErrorActionPreference = 'Stop'
# Test-only stand-in for the product window. It exists so the real inner/outer no-input
# chain can be exercised without the product application; it never receives or sends input.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
$form = New-Object System.Windows.Forms.Form
$form.Text = 'SEC215-NoInput-QtStub'
$form.Name = 'sec215NoInputQtStub'
$form.Width = 640
$form.Height = 480
$form.StartPosition = 'CenterScreen'
$readyPath = Join-Path $RoundPath 'stub-qt-ready.json'
$exitPath = Join-Path $RoundPath 'stub-qt-exit.json'
$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = [Math]::Max(1000, $AutoCloseMs)
$timer.add_Tick({ $timer.Stop(); $form.Close() })
$form.add_Shown({
    $processStartTimeUtc = $null
    $executablePath = $null
    $commandLine = $null
    try { $processStartTimeUtc = (Get-Process -Id $PID -ErrorAction Stop).StartTime.ToUniversalTime().ToString('o') } catch {}
    try { $executablePath = [string](Get-Process -Id $PID -ErrorAction Stop).Path } catch {}
    try { $cim = Get-CimInstance Win32_Process -Filter ("ProcessId=" + $PID) -ErrorAction Stop; if ($cim) { $commandLine = [string]$cim.CommandLine } } catch {}
    $ready = [ordered]@{
        pid = $PID; hwnd = [int64]$form.Handle; title = $form.Text; at = [DateTime]::UtcNow.ToString('o')
        processStartTimeUtc = $processStartTimeUtc; executablePath = $executablePath; commandLine = $commandLine
    }
    [IO.File]::WriteAllText($readyPath, ($ready | ConvertTo-Json -Compress), (New-Object System.Text.UTF8Encoding -ArgumentList $false))
    $timer.Start()
    $form.Activate()
})
$form.add_FormClosed({
    $exit = [ordered]@{ pid = $PID; hwnd = [int64]$form.Handle; at = [DateTime]::UtcNow.ToString('o'); exitCode = 0 }
    [IO.File]::WriteAllText($exitPath, ($exit | ConvertTo-Json -Compress), (New-Object System.Text.UTF8Encoding -ArgumentList $false))
})
[System.Windows.Forms.Application]::Run($form)
exit 0
