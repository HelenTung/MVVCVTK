$ErrorActionPreference = 'Stop'
# Pure process-ownership classification and identity decisions for the no-input chain
# harness. Rows are CIM-shaped objects: ProcessId, ParentProcessId, Name, CreationDate,
# ExecutablePath, CommandLine. KnownRoots maps pid -> @{ createdTicks; executablePath; source }.
# No function here starts or terminates a process.
function Test-Sec215HandleIdentity {
    param($ExpectedTicks, [string]$ExpectedPath, $ObservedTicks, [string]$ObservedPath)
    $reasons = New-Object System.Collections.Generic.List[string]
    $expected = ConvertTo-Sec215MicrosecondTicks $ExpectedTicks
    $observed = ConvertTo-Sec215MicrosecondTicks $ObservedTicks
    if ($null -eq $expected) { $reasons.Add('expected-creation-missing') }
    if ([string]::IsNullOrWhiteSpace($ExpectedPath)) { $reasons.Add('expected-image-missing') }
    if ($null -eq $observed) { $reasons.Add('observed-creation-missing') }
    if ([string]::IsNullOrWhiteSpace($ObservedPath)) { $reasons.Add('observed-image-missing') }
    if ($reasons.Count -eq 0) {
        if ([int64]$expected -ne [int64]$observed) { $reasons.Add('creation-mismatch') }
        if (-not [string]::Equals($ObservedPath, $ExpectedPath, [StringComparison]::OrdinalIgnoreCase)) { $reasons.Add('image-mismatch') }
    }
    return [ordered]@{
        matches = ($reasons.Count -eq 0)
        reasons = @($reasons.ToArray())
        expectedTicks = $expected
        observedTicks = $observed
    }
}

function Get-Sec215ObserverRootIdentity {
    param($LaunchRecord, $StartRecord, $PriorityReadyRecord, [string]$RoundName = '', [string]$ObserverScriptSha = '', [int]$OuterWrapperPid = 0)
    if ([string]::IsNullOrWhiteSpace($RoundName) -or [string]::IsNullOrWhiteSpace($ObserverScriptSha) -or $OuterWrapperPid -le 0) {
        return [ordered]@{ pid = 0; identity = $null; source = 'none'; complete = $false; ticks = $null; executablePath = ''; unconfirmed = $true }
    }
    foreach ($candidate in @(
            @{ source = 'observer-launch'; record = $LaunchRecord },
            @{ source = 'outer-start'; record = $StartRecord },
            @{ source = 'priority-ready'; record = $PriorityReadyRecord })) {
        $record = $candidate.record
        if ($null -eq $record) { continue }
        if ([string]$record.round -ne $RoundName) { continue }
        if ([string]$record.observerScriptSha -ne $ObserverScriptSha) { continue }
        if ([int]$record.outerWrapperPid -ne $OuterWrapperPid) { continue }
        $observerPid = [int]$record.observerPid
        $identity = $record.observerIdentity
        if ($observerPid -le 0 -or $null -eq $identity) { continue }
        if ($null -ne $identity.pid -and [int]$identity.pid -ne $observerPid) { continue }
        $ticks = ConvertTo-Sec215MicrosecondTicks $identity.processStartTimeUtc
        $path = [string]$identity.executablePath
        if ($null -eq $ticks -or [string]::IsNullOrWhiteSpace($path)) { continue }
        return [ordered]@{
            pid = $observerPid; identity = $identity; source = $candidate.source
            complete = $true; ticks = $ticks; executablePath = $path; unconfirmed = $false
        }
    }
    return [ordered]@{ pid = 0; identity = $null; source = 'none'; complete = $false; ticks = $null; executablePath = ''; unconfirmed = $true }
}

function Get-Sec215ProcessOwnership {
    param(
        [object[]]$Rows = @(),
        [hashtable]$KnownRoots = @{},
        [int]$HarnessPid = 0,
        [string]$RoundPath = '',
        [string]$BasePath = '',
        [string[]]$TerminableNames = @('pwsh.exe', 'powershell.exe', 'QtFeatureManual.exe', 'cmd.exe')
    )
    $byPid = @{}
    foreach ($row in @($Rows)) {
        if ($null -eq $row) { continue }
        $byPid[[int]$row.ProcessId] = $row
    }
    # Harness body plus its ancestor chain. Ancestor edges are accepted only when the
    # creation order is consistent, so a reused parent PID cannot widen the exclusion set.
    $excluded = New-Object System.Collections.Generic.HashSet[int]
    if ($HarnessPid -gt 0) {
        [void]$excluded.Add($HarnessPid)
        $cursor = $HarnessPid
        $loops = 0
        while ($byPid.ContainsKey($cursor) -and $loops -lt 64) {
            $childRow = $byPid[$cursor]
            $parentId = [int]$childRow.ParentProcessId
            if ($parentId -le 0 -or -not $byPid.ContainsKey($parentId)) { break }
            $childTicks = ConvertTo-Sec215MicrosecondTicks $childRow.CreationDate
            $parentTicks = ConvertTo-Sec215MicrosecondTicks $byPid[$parentId].CreationDate
            if ($null -eq $childTicks -or $null -eq $parentTicks -or $parentTicks -gt $childTicks) { break }
            [void]$excluded.Add($parentId)
            $cursor = $parentId
            $loops++
        }
    }
    $failures = New-Object System.Collections.Generic.List[object]
    $validRootIds = New-Object System.Collections.Generic.HashSet[int]
    $presentVerifiedRootIds = New-Object System.Collections.Generic.HashSet[int]
    $rejectedRootIds = New-Object System.Collections.Generic.HashSet[int]
    $roots = New-Object System.Collections.Generic.List[object]
    foreach ($pidKey in @($KnownRoots.Keys)) {
        $pidInt = [int]$pidKey
        $expected = $KnownRoots[$pidKey]
        $expectedTicks = if ($null -ne $expected) { ConvertTo-Sec215MicrosecondTicks $expected.createdTicks } else { $null }
        $expectedPath = if ($null -ne $expected) { [string]$expected.executablePath } else { '' }
        $source = if ($null -ne $expected) { [string]$expected.source } else { '' }
        if ($null -eq $expectedTicks -or [string]::IsNullOrWhiteSpace($expectedPath)) {
            $failures.Add([ordered]@{ pid = $pidInt; source = $source; reasons = @('registered-identity-incomplete') })
            [void]$rejectedRootIds.Add($pidInt)
            $roots.Add([ordered]@{ pid = $pidInt; source = $source; state = 'rejected-incomplete'; createdTicks = $expectedTicks; executablePath = $expectedPath })
            continue
        }
        if (-not $byPid.ContainsKey($pidInt)) {
            [void]$validRootIds.Add($pidInt)
            $roots.Add([ordered]@{ pid = $pidInt; source = $source; state = 'absent-complete'; createdTicks = $expectedTicks; executablePath = $expectedPath })
            continue
        }
        $row = $byPid[$pidInt]
        $decision = Test-Sec215HandleIdentity -ExpectedTicks $expectedTicks -ExpectedPath $expectedPath -ObservedTicks $row.CreationDate -ObservedPath ([string]$row.ExecutablePath)
        if ($decision.matches) {
            [void]$validRootIds.Add($pidInt)
            [void]$presentVerifiedRootIds.Add($pidInt)
            $roots.Add([ordered]@{ pid = $pidInt; source = $source; state = 'present-verified'; createdTicks = $expectedTicks; executablePath = $expectedPath; observedTicks = $decision.observedTicks })
        } else {
            $failures.Add([ordered]@{ pid = $pidInt; source = $source; reasons = @($decision.reasons) })
            [void]$rejectedRootIds.Add($pidInt)
            $roots.Add([ordered]@{ pid = $pidInt; source = $source; state = 'rejected-mismatch'; createdTicks = $expectedTicks; executablePath = $expectedPath; observedTicks = $decision.observedTicks; reasons = @($decision.reasons) })
        }
    }
    # Traversal authorizes only verified roots and live descendants whose parent edge is
    # present in this snapshot (or a complete registered root that already exited) and whose
    # creation time is not earlier than the parent instance. Rejected roots and descendants
    # of excluded processes are never re-included.
    $ownedIds = New-Object System.Collections.Generic.HashSet[int]
    foreach ($id in $validRootIds) {
        if ($byPid.ContainsKey($id) -and -not $excluded.Contains($id) -and -not $rejectedRootIds.Contains($id)) { [void]$ownedIds.Add($id) }
    }
    $changed = $true
    while ($changed) {
        $changed = $false
        foreach ($row in $byPid.Values) {
            $id = [int]$row.ProcessId
            $parentId = [int]$row.ParentProcessId
            if ($ownedIds.Contains($id) -or $excluded.Contains($id) -or $rejectedRootIds.Contains($id)) { continue }
            if ($excluded.Contains($parentId) -or $rejectedRootIds.Contains($parentId)) { continue }
            $parentTicks = $null
            if ($ownedIds.Contains($parentId) -and $byPid.ContainsKey($parentId)) {
                $parentTicks = ConvertTo-Sec215MicrosecondTicks $byPid[$parentId].CreationDate
            } elseif ($validRootIds.Contains($parentId)) {
                if ($byPid.ContainsKey($parentId)) {
                    $parentTicks = ConvertTo-Sec215MicrosecondTicks $byPid[$parentId].CreationDate
                } else {
                    $parentTicks = ConvertTo-Sec215MicrosecondTicks $KnownRoots[$parentId].createdTicks
                }
            } else {
                continue
            }
            $childTicks = ConvertTo-Sec215MicrosecondTicks $row.CreationDate
            if ($null -eq $parentTicks -or $null -eq $childTicks -or [int64]$childTicks -lt [int64]$parentTicks) { continue }
            [void]$ownedIds.Add($id)
            $changed = $true
        }
    }
    $owned = New-Object System.Collections.Generic.List[object]
    foreach ($id in @($ownedIds)) {
        if ($excluded.Contains($id) -or $rejectedRootIds.Contains($id)) { continue }
        $row = $byPid[$id]
        if ($null -eq $row) { continue }
        $rowTicks = ConvertTo-Sec215MicrosecondTicks $row.CreationDate
        $rowPath = [string]$row.ExecutablePath
        if ($null -eq $rowTicks -or [string]::IsNullOrWhiteSpace($rowPath)) {
            $failures.Add([ordered]@{ pid = $id; source = 'owned-descendant'; reasons = @('creation-time-or-image-missing') })
            continue
        }
        $owned.Add([ordered]@{
            pid = $id; parentPid = [int]$row.ParentProcessId; name = [string]$row.Name
            createdTicks = [int64]$rowTicks; executablePath = $rowPath; commandLine = [string]$row.CommandLine
            authorizedRoot = $presentVerifiedRootIds.Contains($id)
            terminable = ($presentVerifiedRootIds.Contains($id) -and ($TerminableNames -contains [string]$row.Name))
        })
    }
    $unowned = New-Object System.Collections.Generic.List[object]
    foreach ($row in $byPid.Values) {
        $id = [int]$row.ProcessId
        if ($excluded.Contains($id) -or $ownedIds.Contains($id)) { continue }
        $commandLine = [string]$row.CommandLine
        $hitRound = (-not [string]::IsNullOrWhiteSpace($RoundPath)) -and $commandLine.IndexOf($RoundPath, [StringComparison]::OrdinalIgnoreCase) -ge 0
        $hitBase = (-not [string]::IsNullOrWhiteSpace($BasePath)) -and $commandLine.IndexOf($BasePath, [StringComparison]::OrdinalIgnoreCase) -ge 0
        $rejected = $rejectedRootIds.Contains($id)
        if ($rejected -or $hitRound -or $hitBase) {
            $unowned.Add([ordered]@{ pid = $id; name = [string]$row.Name; commandLine = $commandLine; reason = if ($rejected) { 'identity-rejected' } else { 'command-line-reference-only' } })
        }
    }
    return [ordered]@{
        owned = @($owned.ToArray())
        unowned = @($unowned.ToArray())
        failures = @($failures.ToArray())
        roots = @($roots.ToArray())
        excludedPids = @($excluded)
        rejectedRootPids = @($rejectedRootIds)
        authorizedRootPids = @($presentVerifiedRootIds)
    }
}

# Self-only evaluation of one stop attempt. Every path keeps the real native/query fields so
# the per-item evidence says what was observed instead of collapsing to a best guess. A PID
# is recorded as already exited only when the presence query itself succeeded and returned no
# row; a presence query error stays unknown and can never authorize the exited status. An
# empty native handle after a successful OpenProcess (OpenError = 0) is an identity-query
# failure, not an open failure, because the handle was opened and then closed by native.
function Resolve-Sec215StopOutcome {
    param(
        $OpenResult,
        [bool]$PresenceQueryOk = $false,
        $PresenceListed = $null,
        [string]$PresenceError = '',
        $IdentityDecision,
        $TerminateResult
    )
    $record = [ordered]@{
        status = 'error'
        openError = if ($null -ne $OpenResult) { [int]$OpenResult.OpenError } else { -1 }
        imageQueryOk = if ($null -ne $OpenResult) { [bool]$OpenResult.ImageQueryOk } else { $false }
        creationQueryOk = if ($null -ne $OpenResult) { [bool]$OpenResult.CreationQueryOk } else { $false }
        identityComplete = if ($null -ne $OpenResult) { [bool]$OpenResult.IdentityComplete } else { $false }
        observedTicks = if ($null -ne $OpenResult) { $OpenResult.CreationTicksUtc } else { $null }
        observedPath = if ($null -ne $OpenResult) { [string]$OpenResult.ImagePath } else { '' }
        presenceQueryOk = $PresenceQueryOk
        presenceListed = $PresenceListed
        presenceError = $PresenceError
        reasons = @()
        reason = ''
        terminateRequested = $false
        waitResult = $null
        waitConfirmed = $false
        waitTimedOut = $null
        waitFailed = $null
    }
    if ($null -eq $OpenResult) {
        $record.reason = 'no-open-result'
        return $record
    }
    if ($record.openError -ne 0) {
        $record.status = if ($PresenceQueryOk -and $PresenceListed -eq $false) { 'skipped-exited-confirmed' } else { 'open-failed' }
        if ($record.status -eq 'open-failed') {
            $record.reason = if ($PresenceQueryOk) { 'open-failed-process-present' } elseif (-not [string]::IsNullOrEmpty($PresenceError)) { 'open-failed-presence-query-error' } else { 'open-failed' }
        }
        return $record
    }
    if (-not $record.identityComplete) {
        $record.status = 'identity-query-failed'
        $record.reason = if (-not $record.imageQueryOk -and -not $record.creationQueryOk) { 'image-and-creation-query-failed' } elseif (-not $record.imageQueryOk) { 'image-query-failed' } else { 'creation-query-failed' }
        return $record
    }
    if ($null -eq $IdentityDecision) {
        $record.reason = 'identity-decision-missing'
        return $record
    }
    $record.reasons = @($IdentityDecision.reasons)
    if ($null -ne $IdentityDecision.observedTicks) { $record.observedTicks = $IdentityDecision.observedTicks }
    if (-not $IdentityDecision.matches) { $record.status = 'identity-mismatch'; return $record }
    if ($null -eq $TerminateResult) {
        $record.reason = 'terminate-result-missing'
        return $record
    }
    $record.terminateRequested = [bool]$TerminateResult.TerminateRequested
    $record.waitResult = [uint32]$TerminateResult.WaitResult
    $record.waitConfirmed = [bool]$TerminateResult.WaitConfirmed
    $record.waitTimedOut = [bool]$TerminateResult.WaitTimedOut
    $record.waitFailed = [bool]$TerminateResult.WaitFailed
    if (-not $record.terminateRequested) { $record.status = 'terminate-failed'; $record.reason = 'terminate-api-failed' }
    elseif ($record.waitConfirmed) { $record.status = 'terminated-confirmed' }
    else { $record.status = 'terminate-requested-unconfirmed' }
    return $record
}

# Self-only evaluation of the outer wrapper termination. A kill request that succeeded stays
# requested even when the following wait throws: the exit is unconfirmed, not unrequested.
function Resolve-Sec215OuterTerminationOutcome {
    param(
        [bool]$KillRequested = $false,
        [string]$KillError = '',
        $WaitConfirmed = $null,
        [string]$WaitError = ''
    )
    if (-not $KillRequested) {
        return [ordered]@{ status = 'terminate-failed'; terminateRequested = $false; waitConfirmed = $false; killError = $KillError; waitError = $WaitError }
    }
    if (-not [string]::IsNullOrEmpty($WaitError)) {
        return [ordered]@{ status = 'terminate-requested-unconfirmed'; terminateRequested = $true; waitConfirmed = $false; killError = ''; waitError = $WaitError }
    }
    if ($WaitConfirmed -eq $true) {
        return [ordered]@{ status = 'terminated-confirmed'; terminateRequested = $true; waitConfirmed = $true; killError = ''; waitError = '' }
    }
    return [ordered]@{ status = 'terminate-requested-unconfirmed'; terminateRequested = $true; waitConfirmed = $false; killError = ''; waitError = '' }
}
