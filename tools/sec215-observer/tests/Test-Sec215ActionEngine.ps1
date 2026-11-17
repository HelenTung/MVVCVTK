param(
    [string]$EvidenceDir = 'E:\ctdata\temp\sec215-action-engine-20261114'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$engine = Join-Path $root 'Invoke-Sec215Action.ps1'
$catalog = Join-Path $root 'sec215-real-actions.config.json'
$helper = Join-Path $PSScriptRoot 'Start-Sec215SyntheticWindow.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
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

if (Test-Path -LiteralPath $EvidenceDir) { Remove-Item -LiteralPath $EvidenceDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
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
$windowPid = 0
try {
    $windowProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $helper, '-ReadyPath', $readyPath, '-StopPath', $stopPath, '-Title', $title) -PassThru -WindowStyle Normal -RedirectStandardOutput $helperOut -RedirectStandardError $helperErr
    $deadline = (Get-Date).AddSeconds(20)
    while (-not (Test-Path -LiteralPath $readyPath) -and (Get-Date) -lt $deadline -and -not $windowProcess.HasExited) { Start-Sleep -Milliseconds 100 }
    $ready = Read-Json $readyPath
    Add-Check 'synthetic_window_ready' ($null -ne $ready -and [int]$ready.pid -gt 0) $(if ($ready) { 'pid=' + $ready.pid + ' hwnd=' + $ready.hwnd } else { 'no ready file' })
    if ($null -eq $ready) { throw 'synthetic window did not become ready' }
    $windowPid = [int]$ready.pid

    $guardOut = Join-Path $EvidenceDir 'guard-negative.json'
    $guardProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'Stub-InputGuardNegative.ps1'), '-WindowPid', [string]$windowPid, '-Title', $title, '-OutPath', $guardOut) -Wait -PassThru -WindowStyle Hidden
    $guard = Read-Json $guardOut
    $guardResults = if ($guard) { @($guard.results) } else { @() }
    $guardEvidence = if ($guard) { @($guard.evidence) } else { @() }
    $failedGuardEvidence = @($guardEvidence | Where-Object { $_.ok -eq $false })
    $hasKeys = @($failedGuardEvidence | Where-Object { [string]$_.stage -like 'negative.keys*' }).Count -gt 0
    $hasText = @($failedGuardEvidence | Where-Object { [string]$_.stage -like 'negative.text*' }).Count -gt 0
    $hasClick = @($failedGuardEvidence | Where-Object { [string]$_.stage -like 'negative.click*' }).Count -gt 0
    $allGuardThrew = ($guardResults.Count -eq 3 -and @($guardResults | Where-Object { $_.threw -ne $true }).Count -eq 0)
    Add-Check 'input_guard_negative' ($guardProcess.ExitCode -eq 0 -and $null -ne $guard -and $guard.pass -eq $true -and $allGuardThrew -and $hasKeys -and $hasText -and $hasClick) $(if ($guard) { 'keys=' + $hasKeys + ' text=' + $hasText + ' click=' + $hasClick } else { 'no result' })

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

    function Invoke-EngineAction([string]$IntentId, [string]$RoundPath = $round, [switch]$DryRun) {
        $resultPath = Join-Path $resultsDir ($IntentId + $(if ($DryRun) { '.dryrun' } else { '' }) + '.json')
        $args = @('-NoProfile', '-File', $engine, '-RoundPath', $RoundPath, '-IntentId', $IntentId,
            '-CatalogPath', $catalog, '-QtPid', [string]$windowPid, '-QtProcessName', 'pwsh.exe',
            '-QtWindowTitleContains', $title, '-ResultPath', $resultPath, '-ScreenshotDir', $shots)
        if ($DryRun) { $args += '-DryRun' }
        $process = Start-Process -FilePath $pwsh -ArgumentList $args -Wait -PassThru -WindowStyle Hidden
        $result = Read-Json $resultPath
        return [pscustomobject]@{ exitCode = $process.ExitCode; result = $result; resultPath = $resultPath }
    }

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

    $intents = @(Get-Content -LiteralPath (Join-Path $root 'caller-intents.txt') -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    $actionResults = New-Object System.Collections.Generic.List[object]
    foreach ($intent in $intents) {
        $run = Invoke-EngineAction $intent
        $actionResults.Add([ordered]@{ intentId = $intent; exitCode = $run.exitCode; result = $run.result })
        $ok = ($run.exitCode -eq 0 -and $null -ne $run.result -and $run.result.success -eq $true)
        Add-Check ('action.' + $intent) $ok $(if ($run.result) { 'mode=' + [string]$run.result.operation + ' selector=' + [string]$run.result.selectorUsed + ' error=' + [string]$run.result.error } else { 'no result exit=' + $run.exitCode })
        if (-not $ok) { break }
    }

    try {
        $shotIntents = @('I0002_OPEN_IMPORT', 'I0003_CHOOSE_FILE', 'I0004_TYPE_RAW_PATH', 'I0005_CONFIRM_RAW_FILE', 'I0020_IMPORT_04_RAW', 'I0022_GENERATE_FORMAL1', 'I0024_FIND_KEEP_FORMAL1_MENU', 'I0026_EXPAND_SURFACE_PAGE_ACTIONS', 'I0027_GENERATE_FORMAL2_SAME_AUTO')
        foreach ($intent in $shotIntents) {
            $entry = @($actionResults | Where-Object { $_.intentId -eq $intent })[0]
            if ($null -eq $entry -or $null -eq $entry.result) { Add-Check ('screenshot.' + $intent) $false 'no result'; continue }
            $path = [string]$entry.result.screenshot
            Add-Check ('screenshot.' + $intent) ($path -and (Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path).Length -gt 0)) $path
        }

        try {
            Add-Check 'all_27_actions_attempted' ($actionResults.Count -eq 27) ('count=' + $actionResults.Count)
        } catch {
            Add-Check 'all_27_actions_attempted.error' $false $_.Exception.Message
        }
        try {
            $failedActions = @($actionResults | Where-Object { $_.exitCode -ne 0 -or $null -eq $_.result -or $_.result.success -ne $true })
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
