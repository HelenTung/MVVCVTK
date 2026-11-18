param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-real-action-callers-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$template = Join-Path $root 'caller.real-actions.template.ps1'
$generator = Join-Path $root 'New-Sec215RealActionCallers.ps1'
$callerDir = Join-Path $root 'callers-real'
$intentList = Join-Path $root 'caller-intents.txt'
$stubSuccess = Join-Path $PSScriptRoot 'Stub-RealActionSuccess.ps1'
$stubFailure = Join-Path $PSScriptRoot 'Stub-RealActionFailure.ps1'
$stubStop = Join-Path $PSScriptRoot 'Stub-RealActionStop.ps1'
$stubNoResult = Join-Path $PSScriptRoot 'Stub-RealActionNoResult.ps1'
$stubSlow = Join-Path $PSScriptRoot 'Stub-RealActionSlow.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
. (Join-Path $root 'Sec215.Common.ps1')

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
    $Value | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $Path -Encoding UTF8
}
function New-Round([string]$Name, [bool]$WithStatus, [bool]$WithHardEvidence) {
    $dir = Join-Path $EvidenceDir $Name
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    if ($WithStatus) {
        Write-Json (Join-Path $dir 'event-query-status.json') ([ordered]@{
            schemaVersion = 1; querySeq = 1; queryCompletedAt = [DateTime]::UtcNow.ToString('o')
            valid = $true; eventPublishValid = $true; newEventsTotal = 0
            lastGoodApplication = 0; lastGoodSystem = 0; pendingAttribution = $false
        })
    }
    if ($WithHardEvidence) {
        Write-Json (Join-Path $dir 'hard-evidence.json') ([ordered]@{
            buildCount = 0; ownQt = 1; otherQt = 0; resourceAgeMs = 0; identityOk = $true; stopMarkerPresent = $false
        })
    }
    return $dir
}
function Run-Caller([string]$CallerPath, [string]$RoundPath, [string]$ActionScriptPath, [string[]]$ExtraArgs = @()) {
    $resultPath = Join-Path $RoundPath ('action-results\' + (Split-Path -Leaf $CallerPath).Replace('.caller.ps1', '') + '.json')
    $timelinePath = Join-Path $RoundPath 'action-timeline.ndjson'
    $markerPath = Join-Path $RoundPath 'input.marker'
    $args = @(
        '-NoProfile', '-File', $CallerPath, '-RoundPath', $RoundPath,
        '-HardEvidencePath', (Join-Path $RoundPath 'hard-evidence.json'),
        '-ActionScriptPath', $ActionScriptPath,
        '-ResultPath', $resultPath, '-TimelinePath', $timelinePath, '-InputMarkerPath', $markerPath
    ) + $ExtraArgs
    $started = Get-Date
    $process = Start-Process -FilePath $pwsh -ArgumentList $args -Wait -PassThru -WindowStyle Hidden
    $elapsed = ((Get-Date) - $started).TotalMilliseconds
    $timeline = $null
    if (Test-Path -LiteralPath $timelinePath -PathType Leaf) {
        $line = Get-Content -LiteralPath $timelinePath -Encoding UTF8 -Tail 1
        try { $timeline = $line | ConvertFrom-Json -ErrorAction Stop } catch { $timeline = $null }
    }
    $result = Read-Json $resultPath
    $resultSha = if (Test-Path -LiteralPath $resultPath -PathType Leaf) { (Get-FileHash -Algorithm SHA256 -LiteralPath $resultPath).Hash } else { $null }
    return [pscustomobject]@{
        exitCode = $process.ExitCode; elapsedMs = $elapsed; timeline = $timeline; result = $result; resultSha = $resultSha
        resultPath = $resultPath; resultExists = (Test-Path -LiteralPath $resultPath -PathType Leaf)
        stopExists = (Test-Path -LiteralPath (Join-Path $RoundPath 'STOP_NEW_BUSINESS.json') -PathType Leaf)
        markerExists = (Test-Path -LiteralPath $markerPath -PathType Leaf)
    }
}

if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
try {
    # 1. AST parse of template, generator, wrappers, stubs.
    $astFiles = @($template, $generator, $stubSuccess, $stubFailure, $stubStop, $stubNoResult, $stubSlow)
    $astFiles += @(Get-ChildItem -LiteralPath $callerDir -Filter '*.caller.ps1' -File | ForEach-Object { $_.FullName })
    $astErrors = @()
    foreach ($file in $astFiles) {
        $tokens = $null; $parseErrors = $null
        [void][System.Management.Automation.Language.Parser]::ParseFile($file, [ref]$tokens, [ref]$parseErrors)
        if (@($parseErrors).Count) { $astErrors += @($parseErrors | ForEach-Object { $file + ': ' + $_.Message }) }
    }
    Add-Check 'ast_zero_errors' (@($astErrors).Count -eq 0) (@($astErrors) -join '; ')

    # 2. 27 wrappers and regeneration consistency.
    $intents = @(Get-Content -LiteralPath $intentList -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    $callers = @(Get-ChildItem -LiteralPath $callerDir -Filter '*.caller.ps1' -File | Sort-Object Name)
    Add-Check 'callers.count_27' ($callers.Count -eq 27) ('count=' + $callers.Count)
    $expectedNames = @($intents | ForEach-Object { $_ + '.caller.ps1' })
    $actualNames = @($callers | ForEach-Object { $_.Name })
    Add-Check 'callers.names_match_intents' (($expectedNames -join '|') -eq ($actualNames -join '|')) ''
    $regen = Join-Path $EvidenceDir 'regen'
    & $generator -OutputDir $regen -IntentListPath $intentList | Out-Null
    $regenOk = $true
    foreach ($name in $expectedNames) {
        $a = Join-Path $callerDir $name; $b = Join-Path $regen $name
        if (-not (Test-Path -LiteralPath $b)) { $regenOk = $false; break }
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $a).Hash -ne (Get-FileHash -Algorithm SHA256 -LiteralPath $b).Hash) { $regenOk = $false; break }
    }
    Add-Check 'callers.regeneration_matches' $regenOk ''
    $intentLiteralOk = $true
    foreach ($intent in $intents) {
        $body = Get-Content -LiteralPath (Join-Path $callerDir ($intent + '.caller.ps1')) -Raw -Encoding UTF8
        $matches = [regex]::Matches($body, "-IntentId '([^']+)'")
        if ($matches.Count -ne 1 -or $matches[0].Groups[1].Value -ne $intent) { $intentLiteralOk = $false; break }
    }
    Add-Check 'callers.one_intent_literal' $intentLiteralOk ''

    # 3. Gate hard STOP: missing hard evidence, no action result, STOP + timeline.
    $rHard = New-Round 'gate-hard' $true $false
    $hard = Run-Caller (Join-Path $callerDir 'I0001_ACTIVATE.caller.ps1') $rHard $stubSuccess
    Add-Check 'gate_hard.exit_2' ($hard.exitCode -eq 2) ('exit=' + $hard.exitCode)
    Add-Check 'gate_hard.stop' ($hard.stopExists) ''
    Add-Check 'gate_hard.timeline' ($null -ne $hard.timeline -and $hard.timeline.sessionStopRequired -eq $true -and $hard.timeline.actionSuccess -eq $false -and $hard.timeline.inputSent -eq $false -and [string]$hard.timeline.actionError -eq 'hard gate') $(if ($hard.timeline) { 'timelineValid=' + $hard.timeline.timelineValid } else { 'no timeline' })
    Add-Check 'gate_hard.no_result' (-not $hard.resultExists) ''

    # 4. Soft no-status + success stub: gate allows, marker/timeline/result consistent.
    $rSoft = New-Round 'soft-success' $false $true
    $soft = Run-Caller (Join-Path $callerDir 'I0002_OPEN_IMPORT.caller.ps1') $rSoft $stubSuccess
    Add-Check 'soft_success.exit_0' ($soft.exitCode -eq 0) ('exit=' + $soft.exitCode)
    Add-Check 'soft_success.no_stop' (-not $soft.stopExists) ''
    Add-Check 'soft_success.timeline' ($null -ne $soft.timeline -and $soft.timeline.actionSuccess -eq $true -and $soft.timeline.inputSent -eq $true -and $soft.timeline.timelineValid -eq $true -and [string]$soft.timeline.actionError -eq '') $(if ($soft.timeline) { 'mode=' + $soft.timeline.actionMode } else { 'no timeline' })
    Add-Check 'soft_success.marker' ($soft.markerExists) ''
    Add-Check 'soft_success.result_sha' ($soft.resultExists -and $soft.resultSha -eq [string]$soft.timeline.actionResultSha256) ('sha=' + $soft.resultSha)

    # 5. Soft + dry-run: no marker, inputSent false.
    $rDry = New-Round 'soft-dryrun' $false $true
    $dry = Run-Caller (Join-Path $callerDir 'I0002_OPEN_IMPORT.caller.ps1') $rDry $stubSuccess @('-DryRun')
    Add-Check 'dryrun.exit_0' ($dry.exitCode -eq 0) ('exit=' + $dry.exitCode)
    Add-Check 'dryrun.timeline' ($null -ne $dry.timeline -and $dry.timeline.actionSuccess -eq $true -and $dry.timeline.inputSent -eq $false -and $dry.timeline.dryRun -eq $true) ''
    Add-Check 'dryrun.no_marker' (-not $dry.markerExists) ''

    # 6. Action failure: STOP written, timeline records failure, marker reflects input.
    $rFail = New-Round 'action-failure' $false $true
    $fail = Run-Caller (Join-Path $callerDir 'I0003_CHOOSE_FILE.caller.ps1') $rFail $stubFailure
    Add-Check 'failure.exit_2' ($fail.exitCode -eq 2) ('exit=' + $fail.exitCode)
    Add-Check 'failure.stop' ($fail.stopExists) ''
    Add-Check 'failure.timeline' ($null -ne $fail.timeline -and $fail.timeline.actionSuccess -eq $false -and $fail.timeline.actionStopRequired -eq $true -and [string]$fail.timeline.actionError -eq 'stub failure') ''
    Add-Check 'failure.marker' ($fail.markerExists) ''

    # 7. Action stop signal: STOP exists, timeline stopRequired.
    $rStop = New-Round 'action-stop' $false $true
    $stop = Run-Caller (Join-Path $callerDir 'I0004_TYPE_RAW_PATH.caller.ps1') $rStop $stubStop
    Add-Check 'stop.exit_2' ($stop.exitCode -eq 2) ('exit=' + $stop.exitCode)
    Add-Check 'stop.stop' ($stop.stopExists) ''
    Add-Check 'stop.timeline' ($null -ne $stop.timeline -and $stop.timeline.actionStopRequired -eq $true -and $stop.timeline.actionSuccess -eq $false) ''

    # 8. Action timeout: bounded kill, STOP, timeline invalid, no orphan slow stub.
    $rTimeout = New-Round 'action-timeout' $false $true
    $timeout = Run-Caller (Join-Path $callerDir 'I0005_CONFIRM_RAW_FILE.caller.ps1') $rTimeout $stubSlow @('-ActionTimeoutMs', '500', '-ActionKillGraceMs', '1000')
    Add-Check 'timeout.exit_2' ($timeout.exitCode -eq 2) ('exit=' + $timeout.exitCode)
    Add-Check 'timeout.bounded' ($timeout.elapsedMs -lt 12000) ('elapsedMs=' + [int]$timeout.elapsedMs)
    Add-Check 'timeout.stop' ($timeout.stopExists) ''
    Add-Check 'timeout.timeline' ($null -ne $timeout.timeline -and [string]$timeout.timeline.actionError -match 'timeout' -and $timeout.timeline.timelineValid -eq $false) ''
    Start-Sleep -Milliseconds 500
    $slowOrphans = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine -match 'Stub-RealActionSlow\.ps1' })
    Add-Check 'timeout.no_orphan' ($slowOrphans.Count -eq 0) ('orphans=' + $slowOrphans.Count)

    # 9. Missing result: synthesized failure + STOP.
    $rNoResult = New-Round 'action-no-result' $false $true
    $noResult = Run-Caller (Join-Path $callerDir 'I0006_FOCUS_DIM_X.caller.ps1') $rNoResult $stubNoResult
    Add-Check 'no_result.exit_2' ($noResult.exitCode -eq 2) ('exit=' + $noResult.exitCode)
    Add-Check 'no_result.stop' ($noResult.stopExists) ''
    Add-Check 'no_result.timeline' ($null -ne $noResult.timeline -and [string]$noResult.timeline.actionError -eq 'action result missing' -and $noResult.timeline.timelineValid -eq $false) ''

    # 10. Required timeline schema fields on every recorded line.
    $required = @('actionSuccess', 'actionStopRequired', 'actionExitCode', 'actionMode', 'fallbackUsed', 'actionResultPath', 'actionResultSha256', 'actionError', 'actionDurationMs', 'timelineValid')
    $schemaOk = $true
    Get-ChildItem -LiteralPath $EvidenceDir -Directory | ForEach-Object {
        $tl = Join-Path $_.FullName 'action-timeline.ndjson'
        if (-not (Test-Path -LiteralPath $tl)) { return }
        foreach ($line in @(Get-Content -LiteralPath $tl -Encoding UTF8)) {
            if ([string]::IsNullOrWhiteSpace($line)) { continue }
            try { $obj = $line | ConvertFrom-Json -ErrorAction Stop } catch { $schemaOk = $false; continue }
            foreach ($field in $required) { if ($null -eq $obj.PSObject.Properties[$field]) { $schemaOk = $false } }
        }
    }
    Add-Check 'timeline.required_fields' $schemaOk ''
} catch {
    Add-Check 'test_harness' $false $_.Exception.Message
} finally {
    $slowOrphans = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine -match 'Stub-RealActionSlow\.ps1' })
    foreach ($orphan in $slowOrphans) { try { Stop-Process -Id $orphan.ProcessId -Force -ErrorAction Stop } catch {} }
}

$pass = ($failures.Count -eq 0)
$summary = [ordered]@{
    at = [DateTime]::UtcNow.ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    failures = @($failures.ToArray())
    checks = @($checks.ToArray())
}
$summary | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $EvidenceDir 'TEST_RESULT.json') -Encoding UTF8
if (-not $pass) { Write-Output ('SEC215_REAL_ACTION_CALLERS_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_REAL_ACTION_CALLERS_PASS'
exit 0
