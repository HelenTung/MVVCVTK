param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-process-ownership-20261118'
)
$ErrorActionPreference = 'Stop'
# Offline, in-memory regression for the chain process-ownership and handle-identity rules.
# It creates no real process and terminates no real process; all rows/handles are synthetic.
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $PSScriptRoot 'Sec215.ProcessOwnership.ps1')
if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
$checks = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $failures.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
function New-Row([int]$ProcessId, [int]$ParentPid, [string]$Name, $Created, [string]$Path, [string]$CommandLine) {
    return [pscustomobject]@{ ProcessId = $ProcessId; ParentProcessId = $ParentPid; Name = $Name; CreationDate = $Created; ExecutablePath = $Path; CommandLine = $CommandLine }
}
$t1 = '2026-11-18T08:00:00.0000000Z'
$t2 = '2026-11-18T08:00:01.0000000Z'
$tOld = '2026-11-18T07:59:00.0000000Z'
$nativeTicks = '2026-11-18T11:19:58.3851765Z'
$cimTicks = '2026-11-18T11:19:58.3851760Z'
$laterTicks = '2026-11-18T11:19:58.3851770Z'
$base = 'E:\feature-qt\tmp\sec215-chain-base'
$round = 'E:\feature-qt\tmp\sec215-chain-base\noinput-test'
$pwshPath = 'C:\Program Files\PowerShell\7\pwsh.exe'

# 1. The reviewer's three fake CIM rows: harness self, independent evidence reader, this round's inner.
$rows = @(
    (New-Row 100 0 'pwsh.exe' $t1 $pwshPath ('pwsh -File Test-Sec215NoInputChain.ps1 -EvidenceDir ' + $base)),
    (New-Row 101 0 'pwsh.exe' $t1 $pwshPath ('pwsh -Command Get-ChildItem ' + $base)),
    (New-Row 102 0 'pwsh.exe' $t1 $pwshPath ('pwsh -File inner-observer.ps1 -RoundName noinput-test -BasePath ' + $base))
)
$roots = @{ 102 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$r = Get-Sec215ProcessOwnership -Rows $rows -KnownRoots $roots -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'three_rows.owned_only_registered' ((@($r.owned | ForEach-Object { [int]$_.pid }) -join ',') -eq '102') ('owned=' + (@($r.owned | ForEach-Object { $_.pid }) -join ','))
Add-Check 'three_rows.reader_unowned' ((@($r.unowned | ForEach-Object { [int]$_.pid }) -join ',') -eq '101') ('unowned=' + (@($r.unowned | ForEach-Object { $_.pid }) -join ','))
Add-Check 'three_rows.harness_excluded' (-not (@($r.owned | ForEach-Object { [int]$_.pid }) -contains 100) -and -not (@($r.unowned | ForEach-Object { [int]$_.pid }) -contains 100)) ''

# 2. Harness ancestor chain is excluded; a registered root below the harness is still seeded.
$rowsAncestor = @(
    (New-Row 9 0 'pwsh.exe' $t1 $pwshPath ('pwsh -File Test-Sec215NoInputChain.ps1 -EvidenceDir ' + $base)),
    (New-Row 100 9 'pwsh.exe' $t1 $pwshPath ('pwsh -File Test-Sec215NoInputChain.ps1 -EvidenceDir ' + $base)),
    (New-Row 200 0 'pwsh.exe' $t1 $pwshPath ('pwsh -File inner-observer.ps1 -RoundName noinput-test -BasePath ' + $base)),
    (New-Row 201 200 'pwsh.exe' $t1 $pwshPath ('pwsh -File event-worker.ps1 -RoundPath ' + $round))
)
$rootsAncestor = @{ 200 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$ra = Get-Sec215ProcessOwnership -Rows $rowsAncestor -KnownRoots $rootsAncestor -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'ancestor.excluded' (-not (@($ra.owned | ForEach-Object { [int]$_.pid }) -contains 9) -and -not (@($ra.owned | ForEach-Object { [int]$_.pid }) -contains 100) -and -not (@($ra.unowned | ForEach-Object { [int]$_.pid }) -contains 9)) ''
Add-Check 'ancestor.descendants_owned' (((@($ra.owned | ForEach-Object { [int]$_.pid }) | Sort-Object) -join ',') -eq '200,201') ('owned=' + (@($ra.owned | ForEach-Object { $_.pid }) -join ','))

# 3. Empty creation time on a registered root fails conservatively and blocks its descendants.
$rowsEmpty = @(
    (New-Row 300 0 'pwsh.exe' $null $pwshPath 'pwsh -File inner-observer.ps1'),
    (New-Row 301 300 'pwsh.exe' $t1 $pwshPath 'pwsh -File event-worker.ps1')
)
$rootsEmpty = @{ 300 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$re = Get-Sec215ProcessOwnership -Rows $rowsEmpty -KnownRoots $rootsEmpty -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'empty_time.failure' (@($re.failures).Count -eq 1 -and [int]$re.failures[0].pid -eq 300) ('failures=' + @($re.failures).Count)
Add-Check 'empty_time.no_owned_descendant' (@($re.owned).Count -eq 0) ('owned=' + @($re.owned).Count)

# 4. PID reuse: a registered pid with a different creation time is not owned and does not authorize children.
$rowsReuse = @(
    (New-Row 400 0 'pwsh.exe' $t2 $pwshPath 'pwsh -File unrelated.ps1'),
    (New-Row 401 400 'pwsh.exe' $t1 $pwshPath 'pwsh -File event-worker.ps1')
)
$rootsReuse = @{ 400 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$rr = Get-Sec215ProcessOwnership -Rows $rowsReuse -KnownRoots $rootsReuse -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'pid_reuse.failure' (@($rr.failures).Count -eq 1 -and [int]$rr.failures[0].pid -eq 400) ('failures=' + @($rr.failures).Count)
Add-Check 'pid_reuse.no_owned_child' (@($rr.owned).Count -eq 0) ('owned=' + @($rr.owned).Count)

# 5. Image mismatch on a registered root fails conservatively.
$rowsImage = @((New-Row 500 0 'pwsh.exe' $t1 'C:\Windows\System32\cmd.exe' 'pwsh -File inner-observer.ps1'))
$rootsImage = @{ 500 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$ri = Get-Sec215ProcessOwnership -Rows $rowsImage -KnownRoots $rootsImage -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'image_mismatch.failure' (@($ri.failures).Count -eq 1 -and @($ri.owned).Count -eq 0) ('failures=' + @($ri.failures).Count)

# 6. A complete registered root that already exited authorizes a deterministic descendant created later.
$rowsOrphan = @((New-Row 601 600 'pwsh.exe' $t1 $pwshPath ('pwsh -File event-worker.ps1 -RoundPath ' + $round)))
$rootsOrphan = @{ 600 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$ro = Get-Sec215ProcessOwnership -Rows $rowsOrphan -KnownRoots $rootsOrphan -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'orphan.root_absent_child_owned' (@($ro.owned).Count -eq 1 -and [int]$ro.owned[0].pid -eq 601) ('owned=' + @($ro.owned).Count)

# 7. Missing image on an owned descendant is a failure, not a kill candidate.
$rowsDescImage = @(
    (New-Row 700 0 'pwsh.exe' $t1 $pwshPath 'pwsh -File inner-observer.ps1'),
    (New-Row 701 700 'pwsh.exe' $t1 '' 'pwsh -File event-worker.ps1')
)
$rootsDescImage = @{ 700 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$rdi = Get-Sec215ProcessOwnership -Rows $rowsDescImage -KnownRoots $rootsDescImage -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'descendant_image_missing.failure' (@($rdi.failures).Count -eq 1 -and @($rdi.owned).Count -eq 1 -and [int]$rdi.owned[0].pid -eq 700) ('failures=' + @($rdi.failures).Count + ' owned=' + @($rdi.owned).Count)

# 8. BasePath-only and RoundPath-only references without registration stay diagnostic/unowned.
$rowsReader = @(
    (New-Row 800 0 'pwsh.exe' $t1 $pwshPath ('pwsh -Command Get-ChildItem ' + $base)),
    (New-Row 801 0 'pwsh.exe' $t1 $pwshPath ('pwsh -Command Get-ChildItem ' + $round))
)
$rn = Get-Sec215ProcessOwnership -Rows $rowsReader -KnownRoots @{} -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'references.unowned_not_owned' (@($rn.owned).Count -eq 0 -and @($rn.unowned).Count -eq 2 -and @($rn.failures).Count -eq 0) ('owned=' + @($rn.owned).Count + ' unowned=' + @($rn.unowned).Count)

# 9. Terminable classification is name-based; non-terminable owned rows are residual records only.
$rowsNames = @(
    (New-Row 900 0 'pwsh.exe' $t1 $pwshPath 'pwsh'),
    (New-Row 901 0 'conhost.exe' $t1 'C:\Windows\System32\conhost.exe' 'conhost')
)
$rootsNames = @{
    900 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' }
    901 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = 'C:\Windows\System32\conhost.exe'; source = 'round-registered' }
}
$rz = Get-Sec215ProcessOwnership -Rows $rowsNames -KnownRoots $rootsNames -HarnessPid 100 -RoundPath $round -BasePath $base
$pwshOwned = @($rz.owned | Where-Object { [int]$_.pid -eq 900 })[0]
$conhostOwned = @($rz.owned | Where-Object { [int]$_.pid -eq 901 })[0]
Add-Check 'terminable.flags' ($null -ne $pwshOwned -and $pwshOwned.terminable -eq $true -and $null -ne $conhostOwned -and $conhostOwned.terminable -eq $false) ''

# 10. Handle identity: post-verification PID swap, empty expected image, microsecond precision.
$swap = Test-Sec215HandleIdentity -ExpectedTicks (ConvertTo-Sec215UtcTicks $t1) -ExpectedPath $pwshPath -ObservedTicks (ConvertTo-Sec215UtcTicks $t2) -ObservedPath $pwshPath
Add-Check 'handle_identity.pid_swap' ($swap.matches -eq $false -and @($swap.reasons) -contains 'creation-mismatch') ('reasons=' + (@($swap.reasons) -join ','))
$emptyImage = Test-Sec215HandleIdentity -ExpectedTicks (ConvertTo-Sec215UtcTicks $t1) -ExpectedPath '' -ObservedTicks (ConvertTo-Sec215UtcTicks $t1) -ObservedPath $pwshPath
Add-Check 'handle_identity.expected_image_empty' ($emptyImage.matches -eq $false -and @($emptyImage.reasons) -contains 'expected-image-missing') ('reasons=' + (@($emptyImage.reasons) -join ','))
$precision = Test-Sec215HandleIdentity -ExpectedTicks $nativeTicks -ExpectedPath $pwshPath -ObservedTicks $cimTicks -ObservedPath $pwshPath
Add-Check 'handle_identity.micro_precision' ($precision.matches -eq $true -and [int64]$precision.expectedTicks -eq [int64]$precision.observedTicks) ('expected=' + [string]$precision.expectedTicks + ' observed=' + [string]$precision.observedTicks)
$precisionMismatch = Test-Sec215HandleIdentity -ExpectedTicks $nativeTicks -ExpectedPath $pwshPath -ObservedTicks $laterTicks -ObservedPath $pwshPath
Add-Check 'handle_identity.micro_precision_rejects_next_generation' ($precisionMismatch.matches -eq $false -and @($precisionMismatch.reasons) -contains 'creation-mismatch') ''

# 11. Absent roots with incomplete identity are diagnostics/failures and cannot authorize descendants.
$rowsAbsentIncomplete = @((New-Row 1001 1000 'pwsh.exe' $t1 $pwshPath 'pwsh -File event-worker.ps1'))
$rootsAbsentIncomplete = @{ 1000 = [ordered]@{ createdTicks = $null; executablePath = ''; source = 'session-json' } }
$rai = Get-Sec215ProcessOwnership -Rows $rowsAbsentIncomplete -KnownRoots $rootsAbsentIncomplete -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'absent_root_incomplete.failure' (@($rai.failures).Count -eq 1 -and @($rai.owned).Count -eq 0) ('failures=' + @($rai.failures).Count + ' owned=' + @($rai.owned).Count)

# 12. A child created before its parent instance is not owned (present and absent parent cases).
$rowsEarlyPresent = @(
    (New-Row 1100 0 'pwsh.exe' $t2 $pwshPath 'pwsh -File inner-observer.ps1'),
    (New-Row 1101 1100 'pwsh.exe' $tOld $pwshPath 'pwsh -File unrelated.ps1')
)
$rootsEarlyPresent = @{ 1100 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t2); executablePath = $pwshPath; source = 'round-registered' } }
$rep = Get-Sec215ProcessOwnership -Rows $rowsEarlyPresent -KnownRoots $rootsEarlyPresent -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'orphan_before_present_parent.not_owned' (@($rep.owned).Count -eq 1 -and [int]$rep.owned[0].pid -eq 1100) ('owned=' + (@($rep.owned | ForEach-Object { $_.pid }) -join ','))
$rowsEarlyAbsent = @((New-Row 1201 1200 'pwsh.exe' $tOld $pwshPath 'pwsh -File unrelated.ps1'))
$rootsEarlyAbsent = @{ 1200 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t2); executablePath = $pwshPath; source = 'round-registered' } }
$rea = Get-Sec215ProcessOwnership -Rows $rowsEarlyAbsent -KnownRoots $rootsEarlyAbsent -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'orphan_before_absent_parent.not_owned' (@($rea.owned).Count -eq 0) ('owned=' + @($rea.owned).Count)

# 13. A rejected registered root cannot be re-included through an owned parent, nor can its children.
$rowsRejected = @(
    (New-Row 1300 0 'pwsh.exe' $t1 $pwshPath 'pwsh -File inner-observer.ps1'),
    (New-Row 1301 1300 'pwsh.exe' $t1 'C:\Windows\System32\cmd.exe' 'pwsh -File wrong-image.ps1'),
    (New-Row 1302 1301 'pwsh.exe' $t1 $pwshPath 'pwsh -File event-worker.ps1')
)
$rootsRejected = @{
    1300 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' }
    1301 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'worker-identity' }
}
$rrj = Get-Sec215ProcessOwnership -Rows $rowsRejected -KnownRoots $rootsRejected -HarnessPid 100 -RoundPath $round -BasePath $base
Add-Check 'rejected_root.not_reincluded' (@($rrj.owned).Count -eq 1 -and [int]$rrj.owned[0].pid -eq 1300 -and @($rrj.failures | Where-Object { [int]$_.pid -eq 1301 }).Count -eq 1) ('owned=' + (@($rrj.owned | ForEach-Object { $_.pid }) -join ',') + ' failures=' + @($rrj.failures).Count)

# 14. Excluded parents block non-root descendants; a registered root under the harness is still seeded.
$rowsExcluded = @(
    (New-Row 1400 0 'pwsh.exe' $t1 $pwshPath ('pwsh -File Test-Sec215NoInputChain.ps1 -EvidenceDir ' + $base)),
    (New-Row 1401 1400 'pwsh.exe' $t1 $pwshPath 'pwsh -File outer-host.ps1'),
    (New-Row 1402 1400 'pwsh.exe' $t1 $pwshPath 'pwsh -File unrelated-child.ps1')
)
$rootsExcluded = @{ 1401 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'outer-handle' } }
$rex = Get-Sec215ProcessOwnership -Rows $rowsExcluded -KnownRoots $rootsExcluded -HarnessPid 1400 -RoundPath $round -BasePath $base
Add-Check 'excluded_blocks_descendants' (@($rex.owned).Count -eq 1 -and [int]$rex.owned[0].pid -eq 1401) ('owned=' + (@($rex.owned | ForEach-Object { $_.pid }) -join ','))

# 15. Observer root selection: launch first, START/priority fallback, round/script/two-level PID binding.
$observerRound = 'noinput-test'
$observerScriptSha = 'A' * 64
$outerWrapperPid = 9999
$identityGood = [pscustomobject]@{ pid = 1500; processStartTimeUtc = $t1; executablePath = $pwshPath }
$launchRecord = [pscustomobject]@{ round = $observerRound; observerScriptSha = $observerScriptSha; observerPid = 1500; outerWrapperPid = $outerWrapperPid; observerIdentity = $identityGood }
$observerLaunch = Get-Sec215ObserverRootIdentity -LaunchRecord $launchRecord -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.launch_preferred' ($observerLaunch.complete -eq $true -and $observerLaunch.source -eq 'observer-launch' -and [int]$observerLaunch.pid -eq 1500) ('source=' + $observerLaunch.source)
$identityEmpty = [pscustomobject]@{ pid = 1501; processStartTimeUtc = $t1; executablePath = '' }
$identityStart = [pscustomobject]@{ pid = 1501; processStartTimeUtc = $t1; executablePath = $pwshPath }
$startRecord = [pscustomobject]@{ round = $observerRound; observerScriptSha = $observerScriptSha; observerPid = 1501; outerWrapperPid = $outerWrapperPid; observerIdentity = $identityStart }
$observerStart = Get-Sec215ObserverRootIdentity -LaunchRecord ([pscustomobject]@{ round = $observerRound; observerScriptSha = $observerScriptSha; observerPid = 1501; outerWrapperPid = $outerWrapperPid; observerIdentity = $identityEmpty }) -StartRecord $startRecord -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.start_fallback' ($observerStart.complete -eq $true -and $observerStart.source -eq 'outer-start') ('source=' + $observerStart.source)
$observerNone = Get-Sec215ObserverRootIdentity -LaunchRecord $null -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.unconfirmed' ($observerNone.complete -eq $false -and $observerNone.unconfirmed -eq $true -and [int]$observerNone.pid -eq 0) ''
$wrongRound = [pscustomobject]@{ round = 'other-round'; observerScriptSha = $observerScriptSha; observerPid = 1500; outerWrapperPid = $outerWrapperPid; observerIdentity = $identityGood }
$observerWrongRound = Get-Sec215ObserverRootIdentity -LaunchRecord $wrongRound -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.round_rejected' ($observerWrongRound.complete -eq $false -and $observerWrongRound.unconfirmed -eq $true) ''
$wrongScript = [pscustomobject]@{ round = $observerRound; observerScriptSha = ('B' * 64); observerPid = 1500; outerWrapperPid = $outerWrapperPid; observerIdentity = $identityGood }
$observerWrongScript = Get-Sec215ObserverRootIdentity -LaunchRecord $wrongScript -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.script_rejected' ($observerWrongScript.complete -eq $false -and $observerWrongScript.unconfirmed -eq $true) ''
$wrongOuter = [pscustomobject]@{ round = $observerRound; observerScriptSha = $observerScriptSha; observerPid = 1500; outerWrapperPid = 8888; observerIdentity = $identityGood }
$observerWrongOuter = Get-Sec215ObserverRootIdentity -LaunchRecord $wrongOuter -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.outer_pid_rejected' ($observerWrongOuter.complete -eq $false -and $observerWrongOuter.unconfirmed -eq $true) ''
$wrongIdentityPid = [pscustomobject]@{ pid = 1502; processStartTimeUtc = $t1; executablePath = $pwshPath }
$wrongPidRecord = [pscustomobject]@{ round = $observerRound; observerScriptSha = $observerScriptSha; observerPid = 1500; outerWrapperPid = $outerWrapperPid; observerIdentity = $wrongIdentityPid }
$observerWrongPid = Get-Sec215ObserverRootIdentity -LaunchRecord $wrongPidRecord -StartRecord $null -PriorityReadyRecord $null -RoundName $observerRound -ObserverScriptSha $observerScriptSha -OuterWrapperPid $outerWrapperPid
Add-Check 'observer_identity.identity_pid_rejected' ($observerWrongPid.complete -eq $false -and $observerWrongPid.unconfirmed -eq $true) ''

# 16. Late but unregistered descendants are diagnostic residuals with no termination authority.
$rowsLatePresent = @(
    (New-Row 1600 0 'pwsh.exe' $t1 $pwshPath 'pwsh -File inner-observer.ps1'),
    (New-Row 1601 1600 'pwsh.exe' $t2 $pwshPath 'pwsh -File unrelated-child.ps1')
)
$rootsLatePresent = @{ 1600 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$rlp = Get-Sec215ProcessOwnership -Rows $rowsLatePresent -KnownRoots $rootsLatePresent -HarnessPid 100 -RoundPath $round -BasePath $base
$lateChildPresent = @($rlp.owned | Where-Object { [int]$_.pid -eq 1601 })[0]
Add-Check 'late_descendant.parent_present.not_terminable' ($null -ne $lateChildPresent -and $lateChildPresent.terminable -eq $false -and $lateChildPresent.authorizedRoot -eq $false -and @($rlp.authorizedRootPids) -notcontains 1601) ('owned=' + (@($rlp.owned | ForEach-Object { $_.pid }) -join ',') + ' authorized=' + (@($rlp.authorizedRootPids) -join ','))
$rowsLateAbsent = @((New-Row 1701 1700 'pwsh.exe' $t2 $pwshPath 'pwsh -File unrelated-child.ps1'))
$rootsLateAbsent = @{ 1700 = [ordered]@{ createdTicks = (ConvertTo-Sec215UtcTicks $t1); executablePath = $pwshPath; source = 'round-registered' } }
$rla = Get-Sec215ProcessOwnership -Rows $rowsLateAbsent -KnownRoots $rootsLateAbsent -HarnessPid 100 -RoundPath $round -BasePath $base
$lateChildAbsent = @($rla.owned | Where-Object { [int]$_.pid -eq 1701 })[0]
Add-Check 'late_descendant.parent_absent.not_terminable' ($null -ne $lateChildAbsent -and $lateChildAbsent.terminable -eq $false -and $lateChildAbsent.authorizedRoot -eq $false -and @($rla.authorizedRootPids).Count -eq 0) ('owned=' + (@($rla.owned | ForEach-Object { $_.pid }) -join ',') + ' authorized=' + (@($rla.authorizedRootPids) -join ','))

# 16. Root details carry source/state for PRE provenance.
$rootDetailVerified = @($r.roots | Where-Object { [int]$_.pid -eq 102 })[0]
Add-Check 'roots.details_recorded' ($null -ne $rootDetailVerified -and $rootDetailVerified.state -eq 'present-verified' -and [string]$rootDetailVerified.source -eq 'round-registered' -and $null -ne $rootDetailVerified.createdTicks -and -not [string]::IsNullOrWhiteSpace([string]$rootDetailVerified.executablePath)) ''

# 17. Cleanup outcome normalization with fake native/query/wait objects only. A presence-query
# error stays unknown and never becomes "already exited"; an empty handle after a successful
# open is an identity-query failure, not an open failure; real fields survive per item.
$fakePresenceError = ''
try { throw 'simulated CIM provider failure' } catch { $fakePresenceError = $_.Exception.Message }
$zeroOpenDenied = [pscustomobject]@{ Handle = [IntPtr]::Zero; OpenError = 5; ImageQueryOk = $false; CreationQueryOk = $false; IdentityComplete = $false; CreationTicksUtc = 0; ImagePath = $null }
$outcomePresenceError = Resolve-Sec215StopOutcome -OpenResult $zeroOpenDenied -PresenceQueryOk $false -PresenceListed $null -PresenceError $fakePresenceError
Add-Check 'stop_outcome.presence_query_error_not_exited' ($outcomePresenceError.status -eq 'open-failed' -and $outcomePresenceError.openError -eq 5 -and $outcomePresenceError.presenceQueryOk -eq $false -and $null -eq $outcomePresenceError.presenceListed -and $outcomePresenceError.presenceError -eq $fakePresenceError) ('status=' + $outcomePresenceError.status + ' openError=' + $outcomePresenceError.openError + ' presenceQueryOk=' + $outcomePresenceError.presenceQueryOk)
$outcomeExited = Resolve-Sec215StopOutcome -OpenResult $zeroOpenDenied -PresenceQueryOk $true -PresenceListed $false
Add-Check 'stop_outcome.confirmed_exit_recorded' ($outcomeExited.status -eq 'skipped-exited-confirmed' -and $outcomeExited.openError -eq 5 -and $outcomeExited.presenceQueryOk -eq $true -and $outcomeExited.presenceListed -eq $false -and $outcomeExited.imageQueryOk -eq $false -and $outcomeExited.terminateRequested -eq $false) ('status=' + $outcomeExited.status + ' openError=' + $outcomeExited.openError)
$outcomePresent = Resolve-Sec215StopOutcome -OpenResult $zeroOpenDenied -PresenceQueryOk $true -PresenceListed $true
Add-Check 'stop_outcome.open_failed_present' ($outcomePresent.status -eq 'open-failed' -and $outcomePresent.presenceListed -eq $true -and $outcomePresent.reason -eq 'open-failed-process-present') ('status=' + $outcomePresent.status + ' reason=' + $outcomePresent.reason)
$zeroOpenQueried = [pscustomobject]@{ Handle = [IntPtr]::Zero; OpenError = 0; ImageQueryOk = $false; CreationQueryOk = $true; IdentityComplete = $false; CreationTicksUtc = 0; ImagePath = $null }
$outcomeIdentityQuery = Resolve-Sec215StopOutcome -OpenResult $zeroOpenQueried -PresenceQueryOk $true -PresenceListed $true
Add-Check 'stop_outcome.identity_query_failed_not_open' ($outcomeIdentityQuery.status -eq 'identity-query-failed' -and $outcomeIdentityQuery.openError -eq 0 -and $outcomeIdentityQuery.imageQueryOk -eq $false -and $outcomeIdentityQuery.creationQueryOk -eq $true -and $outcomeIdentityQuery.reason -eq 'image-query-failed' -and $outcomeIdentityQuery.terminateRequested -eq $false) ('status=' + $outcomeIdentityQuery.status + ' reason=' + $outcomeIdentityQuery.reason)
$completeOpen = [pscustomobject]@{ Handle = [IntPtr]::new(1); OpenError = 0; ImageQueryOk = $true; CreationQueryOk = $true; IdentityComplete = $true; CreationTicksUtc = (ConvertTo-Sec215UtcTicks $t1); ImagePath = $pwshPath }
$decisionMismatch = [pscustomobject]@{ matches = $false; reasons = @('creation-mismatch'); observedTicks = (ConvertTo-Sec215MicrosecondTicks $t2); observedPath = $pwshPath }
$outcomeMismatch = Resolve-Sec215StopOutcome -OpenResult $completeOpen -IdentityDecision $decisionMismatch
Add-Check 'stop_outcome.identity_mismatch_not_terminated' ($outcomeMismatch.status -eq 'identity-mismatch' -and @($outcomeMismatch.reasons) -contains 'creation-mismatch' -and $outcomeMismatch.terminateRequested -eq $false) ('status=' + $outcomeMismatch.status)
$decisionMatch = [pscustomobject]@{ matches = $true; reasons = @(); observedTicks = (ConvertTo-Sec215MicrosecondTicks $t1); observedPath = $pwshPath }
$terminateApiFailed = [pscustomobject]@{ TerminateRequested = $false; WaitResult = [uint32]::MaxValue; WaitConfirmed = $false; WaitTimedOut = $false; WaitFailed = $true }
$outcomeApiFailed = Resolve-Sec215StopOutcome -OpenResult $completeOpen -IdentityDecision $decisionMatch -TerminateResult $terminateApiFailed
Add-Check 'stop_outcome.terminate_api_failed' ($outcomeApiFailed.status -eq 'terminate-failed' -and $outcomeApiFailed.terminateRequested -eq $false -and [uint32]$outcomeApiFailed.waitResult -eq [uint32]::MaxValue -and $outcomeApiFailed.waitFailed -eq $true -and $outcomeApiFailed.waitConfirmed -eq $false) ('status=' + $outcomeApiFailed.status + ' waitResult=' + $outcomeApiFailed.waitResult)
$terminateTimedOut = [pscustomobject]@{ TerminateRequested = $true; WaitResult = [uint32]258; WaitConfirmed = $false; WaitTimedOut = $true; WaitFailed = $false }
$outcomeTimedOut = Resolve-Sec215StopOutcome -OpenResult $completeOpen -IdentityDecision $decisionMatch -TerminateResult $terminateTimedOut
Add-Check 'stop_outcome.wait_timeout_unconfirmed' ($outcomeTimedOut.status -eq 'terminate-requested-unconfirmed' -and $outcomeTimedOut.terminateRequested -eq $true -and [uint32]$outcomeTimedOut.waitResult -eq 258 -and $outcomeTimedOut.waitTimedOut -eq $true -and $outcomeTimedOut.waitConfirmed -eq $false) ('status=' + $outcomeTimedOut.status + ' waitResult=' + $outcomeTimedOut.waitResult)
$terminateConfirmed = [pscustomobject]@{ TerminateRequested = $true; WaitResult = [uint32]0; WaitConfirmed = $true; WaitTimedOut = $false; WaitFailed = $false }
$outcomeConfirmed = Resolve-Sec215StopOutcome -OpenResult $completeOpen -IdentityDecision $decisionMatch -TerminateResult $terminateConfirmed
Add-Check 'stop_outcome.wait_confirmed' ($outcomeConfirmed.status -eq 'terminated-confirmed' -and $outcomeConfirmed.terminateRequested -eq $true -and [uint32]$outcomeConfirmed.waitResult -eq 0 -and $outcomeConfirmed.waitConfirmed -eq $true) ('status=' + $outcomeConfirmed.status)
$outerKillFailed = Resolve-Sec215OuterTerminationOutcome -KillRequested $false -KillError 'access denied'
Add-Check 'outer_outcome.kill_failed' ($outerKillFailed.status -eq 'terminate-failed' -and $outerKillFailed.terminateRequested -eq $false -and $outerKillFailed.waitConfirmed -eq $false -and $outerKillFailed.killError -eq 'access denied') ('status=' + $outerKillFailed.status)
$outerWaitThrew = Resolve-Sec215OuterTerminationOutcome -KillRequested $true -WaitConfirmed $null -WaitError 'wait threw'
Add-Check 'outer_outcome.wait_throw_requested_unconfirmed' ($outerWaitThrew.status -eq 'terminate-requested-unconfirmed' -and $outerWaitThrew.terminateRequested -eq $true -and $outerWaitThrew.waitConfirmed -eq $false -and $outerWaitThrew.waitError -eq 'wait threw') ('status=' + $outerWaitThrew.status)
$outerWaitFalse = Resolve-Sec215OuterTerminationOutcome -KillRequested $true -WaitConfirmed $false
Add-Check 'outer_outcome.wait_false_unconfirmed' ($outerWaitFalse.status -eq 'terminate-requested-unconfirmed' -and $outerWaitFalse.terminateRequested -eq $true -and $outerWaitFalse.waitConfirmed -eq $false) ('status=' + $outerWaitFalse.status)
$outerWaitTrue = Resolve-Sec215OuterTerminationOutcome -KillRequested $true -WaitConfirmed $true
Add-Check 'outer_outcome.wait_confirmed' ($outerWaitTrue.status -eq 'terminated-confirmed' -and $outerWaitTrue.terminateRequested -eq $true -and $outerWaitTrue.waitConfirmed -eq $true) ('status=' + $outerWaitTrue.status)

# 18. Chain final summary and residual gate read the real script expressions. Generic
# List[object] cleanup records must be materialized with ToArray; wrapping a List in @()
# throws on PowerShell 7.7. Empty lists must pass the gate and one fake successful
# termination row (forcedCleanup=true) must fail it without any real process.
$chainPath = Join-Path $PSScriptRoot 'Test-Sec215NoInputChain.ps1'
$chainText = Get-Content -LiteralPath $chainPath -Raw -Encoding UTF8
$finalBlockMatch = [regex]::Match($chainText, '(?s)\$testResult = \[ordered\]@\{(?<body>.*?)\n\}')
$finalBlock = $finalBlockMatch.Groups['body'].Value
$finalFieldPatterns = [ordered]@{
    cleanupFailures = 'cleanupFailures = (?<rhs>@\(\$cleanupFailures\.ToArray\(\)\))'
    cleanupSkipped = 'cleanupSkipped = (?<rhs>@\(\$cleanupSkipped\.ToArray\(\)\))'
    cleanupTerminated = 'cleanupTerminated = (?<rhs>@\(\$cleanupTerminated\.ToArray\(\)\))'
}
$finalRhs = [ordered]@{}
$finalFieldsOk = [bool]$finalBlockMatch.Success
foreach ($key in $finalFieldPatterns.Keys) {
    $m = [regex]::Match($finalBlock, $finalFieldPatterns[$key])
    if (-not $m.Success) { $finalFieldsOk = $false; continue }
    $finalRhs[$key] = $m.Groups['rhs'].Value
}
Add-Check 'chain_summary.toarray_fields' ($finalFieldsOk -and $finalRhs.Count -eq 3) ('fields=' + $finalRhs.Count)
$bareWrap = @(Select-String -LiteralPath $chainPath -Pattern '@\(\$(cleanupFailures|cleanupSkipped|cleanupTerminated|checks|failures)\)')
Add-Check 'chain_summary.no_bare_list_wrap' ($bareWrap.Count -eq 0) ('hits=' + $bareWrap.Count)
$emptyFailures = New-Object System.Collections.Generic.List[object]
$emptySkipped = New-Object System.Collections.Generic.List[object]
$emptyTerminated = New-Object System.Collections.Generic.List[object]
$fakeTerminatedRow = [ordered]@{ pid = 4242; status = 'terminated-confirmed'; terminateRequested = $true; waitConfirmed = $true; waitResult = 0 }
$cleanupFailures = $emptyFailures; $cleanupSkipped = $emptySkipped; $cleanupTerminated = $emptyTerminated
$emptyJsonOk = $false
$roundTripOk = $false
$summaryEvalError = ''
try {
    $emptyResult = [ordered]@{}
    foreach ($key in $finalFieldPatterns.Keys) { $emptyResult[$key] = @(Invoke-Expression $finalRhs[$key]) }
    $emptyRoundTrip = $emptyResult | ConvertTo-Json -Depth 8 | ConvertFrom-Json
    $emptyJsonOk = (@($emptyRoundTrip.cleanupFailures).Count -eq 0 -and @($emptyRoundTrip.cleanupSkipped).Count -eq 0 -and @($emptyRoundTrip.cleanupTerminated).Count -eq 0)
    $filledTerminated = New-Object System.Collections.Generic.List[object]
    $filledTerminated.Add($fakeTerminatedRow)
    $cleanupTerminated = $filledTerminated
    $filledResult = [ordered]@{ cleanupTerminated = @(Invoke-Expression $finalRhs['cleanupTerminated']) }
    $filledRoundTrip = $filledResult | ConvertTo-Json -Depth 8 | ConvertFrom-Json
    $roundTripOk = (@($filledRoundTrip.cleanupTerminated).Count -eq 1 -and [int]$filledRoundTrip.cleanupTerminated[0].pid -eq 4242 -and [string]$filledRoundTrip.cleanupTerminated[0].status -eq 'terminated-confirmed' -and $filledRoundTrip.cleanupTerminated[0].waitConfirmed -eq $true)
} catch { $summaryEvalError = $_.Exception.Message }
Add-Check 'chain_summary.json_roundtrip' ($summaryEvalError -eq '' -and $emptyJsonOk -and $roundTripOk) ('empty=' + $emptyJsonOk + ' filled=' + $roundTripOk + ' ' + $summaryEvalError)
$gateMatch = [regex]::Match($chainText, "Add-Check 'chain\.no_residual_processes' \((?<expr>.*?)\) \('preOwned='")
$gateExpr = $gateMatch.Groups['expr'].Value
$preOwnedCount = 0; $postOwnedCount = 0; $preFailureCount = 0; $postFailureCount = 0
$cleanupFailures = $emptyFailures; $cleanupSkipped = $emptySkipped; $cleanupTerminated = $emptyTerminated
$forcedCleanup = $false
$gateClean = $false; $gateCleanError = ''
try { $gateClean = [bool](Invoke-Expression $gateExpr) } catch { $gateCleanError = $_.Exception.Message }
Add-Check 'chain_summary.residual_gate_clean' ($gateMatch.Success -and $gateCleanError -eq '' -and $gateClean -eq $true) ('pass=' + $gateClean + ' ' + $gateCleanError)
$cleanupTerminated = $filledTerminated; $forcedCleanup = $true
$gateForced = $true; $gateForcedError = ''
try { $gateForced = [bool](Invoke-Expression $gateExpr) } catch { $gateForcedError = $_.Exception.Message }
Add-Check 'chain_summary.residual_gate_forced' ($gateForcedError -eq '' -and $gateForced -eq $false) ('pass=' + $gateForced + ' ' + $gateForcedError)
$filledFailures = New-Object System.Collections.Generic.List[object]
$filledFailures.Add([ordered]@{ pid = 4243; status = 'open-failed' })
$cleanupFailures = $filledFailures; $cleanupTerminated = $emptyTerminated; $forcedCleanup = $false
$gateFailure = $true; $gateFailureError = ''
try { $gateFailure = [bool](Invoke-Expression $gateExpr) } catch { $gateFailureError = $_.Exception.Message }
Add-Check 'chain_summary.residual_gate_failure' ($gateFailureError -eq '' -and $gateFailure -eq $false) ('pass=' + $gateFailure + ' ' + $gateFailureError)

$pass = ($failures.Count -eq 0)
$result = [ordered]@{
    schemaVersion = 1
    at = (Get-Date).ToUniversalTime().ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    pureInMemory = $true
    processCreated = $false
    processTerminated = $false
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    pass = $pass
    checks = @($checks.ToArray())
    failures = @($failures.ToArray())
}
$resultPath = Join-Path $EvidenceDir 'PROCESS_OWNERSHIP_RESULT.json'
$result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $resultPath -Encoding UTF8
if (-not $pass) { Write-Output ('SEC215_PROCESS_OWNERSHIP_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_PROCESS_OWNERSHIP_PASS'
exit 0
