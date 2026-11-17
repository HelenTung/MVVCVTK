param(
    [string]$EvidenceDir = 'E:\ctdata\temp\sec215-static-guard-20261117'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$checks = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $failures.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }

$ps1 = @(Get-ChildItem -LiteralPath $root -Recurse -Filter '*.ps1' -File)
$astErrors = @()
foreach ($file in $ps1) {
    $tokens = $null; $parseErrors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$tokens, [ref]$parseErrors)
    if (@($parseErrors).Count) { $astErrors += ($file.FullName + ': ' + (@($parseErrors | ForEach-Object { $_.Message }) -join '; ')) }
}
Add-Check 'ast.all_ps1' ($astErrors.Count -eq 0) ('files=' + $ps1.Count + ' errors=' + $astErrors.Count)

$commonPath = Join-Path $root 'Sec215.Actions.Common.ps1'
$enginePath = Join-Path $root 'Invoke-Sec215Action.ps1'
$stubPath = Join-Path $PSScriptRoot 'Stub-InputGuardNegative.ps1'
$helperPath = Join-Path $PSScriptRoot 'Start-Sec215SyntheticWindow.ps1'
$common = Get-Content -LiteralPath $commonPath -Raw -Encoding UTF8
$engine = Get-Content -LiteralPath $enginePath -Raw -Encoding UTF8
$stub = Get-Content -LiteralPath $stubPath -Raw -Encoding UTF8
$helper = Get-Content -LiteralPath $helperPath -Raw -Encoding UTF8

Add-Check 'guard.function' ($common -match 'function Assert-Sec215ActionInputGuard') ''
Add-Check 'guard.key_release' ($common -match 'function Send-SafetyKeyUp' -and $common -match 'function Send-KeyWithRelease') ''
Add-Check 'guard.mouse_release' ($common -match 'function Send-SafetyMouseUp' -and ([regex]::Matches($common, 'Send-SafetyMouseUp')).Count -ge 2) ''
Add-Check 'guard.no_bypass_primitives' (-not ($common -match 'ClickAt|SendCombo')) ''
Add-Check 'guard.send_counter' ($common -match 'function Reset-Sec215ActionSendCount' -and $common -match 'function Get-Sec215ActionSendCount' -and $common -match 'Add-Sec215ActionSendCount') ''
Add-Check 'guard.hit_test' ($common -match 'function Get-Sec215ActionHitTest' -and $common -match '\-HitTest') ''
Add-Check 'guard.pressed_registry' ($common -match 'function Register-Sec215ActionPressedKey' -and $common -match 'function Unregister-Sec215ActionPressedKey' -and $common -match 'function Get-Sec215ActionUnreleasedKeyCount') ''
Add-Check 'guard.process_identity' ($common -match 'function Set-Sec215ActionExpectedProcessIdentity' -and $common -match 'process identity changed') ''
Add-Check 'guard.focused_pid' ($common -match 'focused pid .* != expected') ''
Add-Check 'engine.focus_checked' ($engine -match 'focus failed before action') ''
Add-Check 'engine.no_post_failure_fallback' (-not ($engine -match 'quickSuccess')) ''
Add-Check 'engine.evidence_fields' ($engine -match 'inputEvidence = @\(Get-Sec215ActionInputEvidence\)' -and $engine -match 'foregroundAfter = Get-Sec215ActionForegroundInfo' -and $engine -match 'focusedAfter = Get-Sec215ActionFocusedElement') ''
Add-Check 'engine.send_count_field' ($engine -match 'sendCount = Get-Sec215ActionSendCount') ''
Add-Check 'engine.pressed_keys_field' ($engine -match 'unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount') ''
Add-Check 'engine.stop_on_input_failure' ($engine -match 'input guard/focus failure' -and $engine -match 'STOP_NEW_BUSINESS') ''
Add-Check 'negative.public_entry' ($stub -match 'Send-Sec215ActionKeySequence' -and $stub -match 'Send-Sec215ActionText' -and $stub -match 'Click-Sec215ActionElement') ''
$headlessPath = Join-Path $PSScriptRoot 'Test-Sec215HeadlessInputNegatives.ps1'
$headless = if (Test-Path -LiteralPath $headlessPath) { Get-Content -LiteralPath $headlessPath -Raw -Encoding UTF8 } else { '' }
Add-Check 'negative.headless_public_entry' ($headless -match 'Send-Sec215ActionKeySequence' -and $headless -match 'Send-Sec215ActionText' -and $headless -match 'sendCount') ''
Add-Check 'helper.no_focus_timer' (-not ($helper -match 'focusTimer|TopMost')) ''
$finalizePath = Join-Path $root 'Finalize-Sec215State.ps1'
$finalizeText = Get-Content -LiteralPath $finalizePath -Raw -Encoding UTF8
Add-Check 'finalize.attribution_bool_distinct' ($finalizeText -cmatch '\$attributionValidBool' -and $finalizeText -cnotmatch '\$attributionValid\s*=') ''
$sessionCommonPath = Join-Path $root 'Sec215.Session.Common.ps1'
$sessionCommonText = Get-Content -LiteralPath $sessionCommonPath -Raw -Encoding UTF8
Add-Check 'ledger.run_binding' ($sessionCommonText -match 'caller not executed in current run' -and $sessionCommonText -match 'callerRunId') ''
Add-Check 'ledger.sha_binding' ($sessionCommonText -match 'resultShaMatches' -and $sessionCommonText -match 'result SHA mismatch with caller record') ''
Add-Check 'ledger.intent_binding' ($sessionCommonText -match 'resultIntentMatches' -and $sessionCommonText -match 'result intentId mismatch') ''
Add-Check 'ledger.caller_window' ($sessionCommonText -match 'resultInsideCallerWindow' -and $sessionCommonText -match 'result timestamp outside caller window') ''
$ledgerProbePath = Join-Path $PSScriptRoot 'Stub-LedgerBindingProbe.ps1'
$ledgerProbe = if (Test-Path -LiteralPath $ledgerProbePath) { Get-Content -LiteralPath $ledgerProbePath -Raw -Encoding UTF8 } else { '' }
Add-Check 'ledger.binding_probe' ($ledgerProbe -match 'sha-mismatch' -and $ledgerProbe -match 'wrong-intent' -and $ledgerProbe -match 'outside-caller-window') ''
$controllerPath = Join-Path $root 'Invoke-Sec215BusinessRound.ps1'
$controllerText = Get-Content -LiteralPath $controllerPath -Raw -Encoding UTF8
Add-Check 'controller.try_finally' ($controllerText -match 'finally \{' -and $controllerText -match 'TestFaultAfterSession') ''

$inputCallSites = @()
foreach ($name in @('SendUnicodeText', 'SendVirtualKey', 'MouseButtonAt')) {
    $inputCallSites += @(Select-String -LiteralPath $commonPath -Pattern ('\[Sec215ActionNative\]::' + $name) | ForEach-Object {
        [ordered]@{ name = $name; line = $_.LineNumber; text = $_.Line.Trim() }
    })
}
Add-Check 'input.direct_callsites_recorded' ($inputCallSites.Count -gt 0) ('count=' + $inputCallSites.Count)

$guardLines = @()
foreach ($pattern in @('function Assert-Sec215ActionInputGuard', 'function Send-Sec215ActionKeySequence', 'function Send-Sec215ActionText', 'function Click-Sec215ActionElement', 'function Click-Sec215ActionPoint', 'function Send-SafetyKeyUp', 'function Send-KeyWithRelease')) {
    $match = Select-String -LiteralPath $commonPath -Pattern ([regex]::Escape($pattern))
    if ($match) { $guardLines += [ordered]@{ pattern = $pattern; line = $match[0].LineNumber } }
}
$engineLines = @()
foreach ($pattern in @('focus failed before action', 'Assert-Sec215ActionInputGuard', 'input guard/focus failure', 'inputEvidence = @\(Get-Sec215ActionInputEvidence\)')) {
    $match = Select-String -LiteralPath $enginePath -Pattern $pattern
    if ($match) { $engineLines += [ordered]@{ pattern = $pattern; line = $match[0].LineNumber } }
}

$result = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    toolRoot = $root
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    pass = ($failures.Count -eq 0)
    checks = @($checks.ToArray())
    failures = @($failures.ToArray())
    astErrors = @($astErrors)
    inputCallSites = @($inputCallSites)
    guardLines = @($guardLines)
    engineLines = @($engineLines)
}
$outPath = Join-Path $EvidenceDir 'STATIC_CHECKS.json'
$result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
Write-Output ('SEC215_STATIC_CHECKS ' + $outPath)
if (-not $result.pass) { exit 1 }
exit 0
