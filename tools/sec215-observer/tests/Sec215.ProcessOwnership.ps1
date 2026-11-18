$ErrorActionPreference = 'Stop'
# Pure process-ownership classification for the no-input chain harness.
# Rows are CIM-shaped objects: ProcessId, ParentProcessId, Name, CreationDate,
# ExecutablePath, CommandLine. KnownRoots maps pid -> @{ createdTicks; executablePath; source }.
# The function starts no process and terminates no process.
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
    $excluded = New-Object System.Collections.Generic.HashSet[int]
    if ($HarnessPid -gt 0) {
        [void]$excluded.Add($HarnessPid)
        $cursor = $HarnessPid
        $loops = 0
        while ($byPid.ContainsKey($cursor) -and $loops -lt 64) {
            $cursor = [int]$byPid[$cursor].ParentProcessId
            if ($cursor -le 0) { break }
            [void]$excluded.Add($cursor)
            $loops++
        }
    }
    $failures = New-Object System.Collections.Generic.List[object]
    $validRootIds = New-Object System.Collections.Generic.HashSet[int]
    foreach ($pidKey in @($KnownRoots.Keys)) {
        $pidInt = [int]$pidKey
        $expected = $KnownRoots[$pidKey]
        if (-not $byPid.ContainsKey($pidInt)) {
            # Previously registered roots may have exited; descendants still carry their parent id.
            [void]$validRootIds.Add($pidInt)
            continue
        }
        $row = $byPid[$pidInt]
        $rowTicks = ConvertTo-Sec215UtcTicks $row.CreationDate
        $rowPath = [string]$row.ExecutablePath
        $reasons = New-Object System.Collections.Generic.List[string]
        if ($null -eq $expected -or $null -eq $expected.createdTicks) {
            $reasons.Add('registered-identity-missing')
        } elseif ($null -eq $rowTicks -or [int64]$rowTicks -ne [int64]$expected.createdTicks) {
            $reasons.Add('creation-time-missing-or-mismatch')
        }
        if ([string]::IsNullOrWhiteSpace($rowPath)) {
            $reasons.Add('image-missing')
        } elseif (-not [string]::IsNullOrWhiteSpace([string]$expected.executablePath) -and $rowPath -ne [string]$expected.executablePath) {
            $reasons.Add('image-mismatch')
        }
        if ($reasons.Count -gt 0) {
            $failures.Add([ordered]@{ pid = $pidInt; source = [string]$expected.source; reasons = @($reasons.ToArray()) })
        } else {
            [void]$validRootIds.Add($pidInt)
        }
    }
    $ownedIds = New-Object System.Collections.Generic.HashSet[int]
    foreach ($id in $validRootIds) {
        if ($byPid.ContainsKey($id) -and -not $excluded.Contains($id)) { [void]$ownedIds.Add($id) }
    }
    $changed = $true
    while ($changed) {
        $changed = $false
        foreach ($row in $byPid.Values) {
            $parent = [int]$row.ParentProcessId
            if (($ownedIds.Contains($parent) -or $validRootIds.Contains($parent)) -and -not $ownedIds.Contains([int]$row.ProcessId)) {
                [void]$ownedIds.Add([int]$row.ProcessId)
                $changed = $true
            }
        }
    }
    $owned = New-Object System.Collections.Generic.List[object]
    foreach ($id in @($ownedIds)) {
        if ($excluded.Contains($id)) { continue }
        $row = $byPid[$id]
        if ($null -eq $row) { continue }
        $rowTicks = ConvertTo-Sec215UtcTicks $row.CreationDate
        $rowPath = [string]$row.ExecutablePath
        if ($null -eq $rowTicks -or [string]::IsNullOrWhiteSpace($rowPath)) {
            $failures.Add([ordered]@{ pid = $id; source = 'owned-descendant'; reasons = @('creation-time-or-image-missing') })
            continue
        }
        $owned.Add([ordered]@{
            pid = $id; parentPid = [int]$row.ParentProcessId; name = [string]$row.Name
            createdTicks = [int64]$rowTicks; executablePath = $rowPath; commandLine = [string]$row.CommandLine
            terminable = ($TerminableNames -contains [string]$row.Name)
        })
    }
    $unowned = New-Object System.Collections.Generic.List[object]
    foreach ($row in $byPid.Values) {
        $id = [int]$row.ProcessId
        if ($excluded.Contains($id) -or $ownedIds.Contains($id)) { continue }
        $commandLine = [string]$row.CommandLine
        if ([string]::IsNullOrWhiteSpace($commandLine)) { continue }
        $hitRound = (-not [string]::IsNullOrWhiteSpace($RoundPath)) -and $commandLine.IndexOf($RoundPath, [StringComparison]::OrdinalIgnoreCase) -ge 0
        $hitBase = (-not [string]::IsNullOrWhiteSpace($BasePath)) -and $commandLine.IndexOf($BasePath, [StringComparison]::OrdinalIgnoreCase) -ge 0
        if ($hitRound -or $hitBase) {
            $unowned.Add([ordered]@{ pid = $id; name = [string]$row.Name; commandLine = $commandLine; reason = 'command-line-reference-only' })
        }
    }
    return [ordered]@{
        owned = @($owned.ToArray())
        unowned = @($unowned.ToArray())
        failures = @($failures.ToArray())
        excludedPids = @($excluded)
    }
}
