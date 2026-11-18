param(
    [string]$CatalogPath = (Join-Path $PSScriptRoot '..\sec215-real-actions.config.json'),
    [string]$EvidenceDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$checks = New-Object System.Collections.Generic.List[object]
$errors = New-Object System.Collections.Generic.List[string]

function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail; at = [DateTime]::UtcNow.ToString('o') })
    if (-not $Pass) { $errors.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}

function Get-Prop($Object, [string]$Name) {
    if ($null -eq $Object) { return $null }
    $p = $Object.PSObject.Properties[$Name]
    if ($null -eq $p) { return $null }
    $v = $p.Value
    # PowerShell unrolls arrays returned from functions; keep single/empty arrays intact.
    if ($v -is [System.Array]) { Write-Output -NoEnumerate $v; return }
    return $v
}

function Test-StringArray($Value) {
    return ($Value -is [System.Array] -and @($Value | Where-Object { -not ($_ -is [string]) }).Count -eq 0)
}

$catalogFull = (Resolve-Path -LiteralPath $CatalogPath).Path
$bytes = [IO.File]::ReadAllBytes($catalogFull)
$bom = ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)
Add-Check 'catalog.utf8-no-bom' (-not $bom) ('bytes=' + $bytes.Length)
$sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $catalogFull).Hash
$catalog = $null
try { $catalog = Get-Content -LiteralPath $catalogFull -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop }
catch { Add-Check 'catalog.json-parse' $false $_.Exception.Message; $catalog = $null }
if ($null -eq $catalog) {
    if ($EvidenceDir) {
        New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
        [ordered]@{ at=[DateTime]::UtcNow.ToString('o'); catalogPath=$catalogFull; catalogSha256=$sha; pass=$false; errors=@($errors); checks=@($checks) } |
            ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $EvidenceDir 'Test-Sec215RealActionCatalog.result.json') -Encoding UTF8
    }
    exit 1
}
Add-Check 'catalog.json-parse' $true ('sha256=' + $sha)

Add-Check 'catalog.schemaVersion' ((Get-Prop $catalog 'schemaVersion') -eq 1) ([string](Get-Prop $catalog 'schemaVersion'))
Add-Check 'catalog.sec215Schema' ((Get-Prop $catalog 'sec215Schema') -eq 1) ([string](Get-Prop $catalog 'sec215Schema'))
Add-Check 'catalog.kind' ((Get-Prop $catalog 'kind') -eq 'sec215-real-actions-catalog') ([string](Get-Prop $catalog 'kind'))
Add-Check 'catalog.frozen' ((Get-Prop $catalog 'frozen') -eq $true) ([string](Get-Prop $catalog 'frozen'))

$app = Get-Prop $catalog 'application'
Add-Check 'application.present' ($null -ne $app) ''
Add-Check 'application.processName' ((Get-Prop $app 'processName') -eq 'QtFeatureManual.exe') ([string](Get-Prop $app 'processName'))
Add-Check 'application.windowTitleContains' ([string](Get-Prop $app 'windowTitleContains') -eq 'ZF-CT') ([string](Get-Prop $app 'windowTitleContains'))
$rawPath = [string](Get-Prop $app 'rawPath')
Add-Check 'application.rawPath' ($rawPath -match '^F:\\data\\.+781x810x1637_0\.035\.raw$') $rawPath
$dims = Get-Prop $app 'dimensions'
$spacings = Get-Prop $app 'spacing'
Add-Check 'application.dimensions' ($null -ne $dims -and (Get-Prop $dims 'X') -eq '781' -and (Get-Prop $dims 'Y') -eq '810' -and (Get-Prop $dims 'Z') -eq '1637') 'X=781 Y=810 Z=1637'
Add-Check 'application.spacing' ($null -ne $spacings -and (Get-Prop $spacings 'X') -eq '0.035' -and (Get-Prop $spacings 'Y') -eq '0.035' -and (Get-Prop $spacings 'Z') -eq '0.035') 'X=Y=Z=0.035'

$defaults = Get-Prop $catalog 'defaults'
$defEvent = Get-Prop $defaults 'event'
$defFailure = Get-Prop $defaults 'failure'
Add-Check 'defaults.event.syncQuery-false' ((Get-Prop $defEvent 'syncQuery') -eq $false) ([string](Get-Prop $defEvent 'syncQuery'))
Add-Check 'defaults.event.continuousPolling-false' ((Get-Prop $defEvent 'continuousPolling') -eq $false) ([string](Get-Prop $defEvent 'continuousPolling'))
Add-Check 'defaults.event.newEvent-hard-stop' ((Get-Prop $defEvent 'newEvent') -eq 'hard-stop') ([string](Get-Prop $defEvent 'newEvent'))
Add-Check 'defaults.event.statusMissing-soft' ((Get-Prop $defEvent 'statusMissing') -eq 'soft') ([string](Get-Prop $defEvent 'statusMissing'))
Add-Check 'defaults.failure.global-stop' ((Get-Prop $defFailure 'action') -eq 'global-stop') ([string](Get-Prop $defFailure 'action'))
Add-Check 'defaults.failure.no-retry' ((Get-Prop $defFailure 'retry') -eq $false) ([string](Get-Prop $defFailure 'retry'))
Add-Check 'defaults.failure.final-still-runs' ((Get-Prop $defFailure 'finalStillRuns') -eq $true) ([string](Get-Prop $defFailure 'finalStillRuns'))

$intentPath = Join-Path $root 'caller-intents.txt'
$intents = @(Get-Content -LiteralPath $intentPath -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
$actionsValue = Get-Prop $catalog 'actions'
$actions = if ($actionsValue -is [System.Array]) { $actionsValue } else { @($actionsValue) }
Add-Check 'actions.count-27' ($actions.Count -eq 27) ('count=' + $actions.Count)
Add-Check 'caller-intents.count-27' ($intents.Count -eq 27) ('count=' + $intents.Count)

$allowedOperations = @('activate', 'invoke', 'setValue', 'setFocus', 'sendKeys', 'rightClick', 'toggle', 'expand')
$allowedTargetKinds = @('window', 'element', 'treeItem')
$allowedScopes = @('window', 'page', 'dialog', 'tree')
$allowedSuccessTypes = @('foreground-window', 'element-visible', 'dialog-visible', 'dialog-gone', 'element-value', 'element-value-normalized-path', 'element-value-unchanged', 'element-enabled', 'focused-element', 'tree-item-visible', 'tree-item-expanded', 'elements-visible', 'menu-opened', 'menu-gone', 'surface-generation', 'allOf')
$allowedFallbacks = @('uia-setfocus', 'setforegroundwindow', 'attach-thread-input', 'msaa-default', 'click-center', 'real-keys', 'uia-focus', 'send-return', 'click-expander', 'click-title', 'click-blank', 'msaa-menu', 'popup-hwnd-screenshot')
$allowedPlaceholders = @('rawPath', 'rawPathNormalized', 'dimX', 'dimY', 'dimZ', 'spacingX', 'spacingY', 'spacingZ')
$knownAutomationIds = @(
    'openVolume', 'prototypePage_import', 'prototypePage_surface', 'import-file', 'import-file-choose',
    'import-dimension-0', 'import-dimension-1', 'import-dimension-2',
    'import-spacing-0', 'import-spacing-1', 'import-spacing-2',
    'import-action', 'surface-run', 'mode-Surface', '1148', '1'
)
$seenIds = @{}
$seenSeqs = @{}
$placeholderPattern = '\$\{([A-Za-z0-9_]+)\}'

function Assert-Placeholders([string]$Text, [string]$Where) {
    foreach ($m in [regex]::Matches($Text, $placeholderPattern)) {
        $name = $m.Groups[1].Value
        if ($allowedPlaceholders -notcontains $name) { Add-Check ('placeholder.known.' + $Where) $false $name }
    }
}

function Test-SuccessNode($Node, [string]$Where) {
    if ($null -eq $Node) { Add-Check ('success.present.' + $Where) $false ''; return }
    $type = [string](Get-Prop $Node 'type')
    if ($allowedSuccessTypes -notcontains $type) { Add-Check ('success.type.' + $Where) $false $type; return }
    if ($type -eq 'allOf') {
        $conditionsValue = Get-Prop $Node 'conditions'
        $conditions = if ($conditionsValue -is [System.Array]) { $conditionsValue } else { @($conditionsValue) }
        Add-Check ('success.allOf.nonempty.' + $Where) ($conditions.Count -ge 2) ('conditions=' + $conditions.Count)
        foreach ($c in $conditions) { Test-SuccessNode $c $Where }
        return
    }
    $scope = [string](Get-Prop $Node 'scope')
    if ($scope -and $allowedScopes -notcontains $scope) { Add-Check ('success.scope.' + $Where) $false $scope }
    $autoId = [string](Get-Prop $Node 'automationId')
    if ($autoId) { Assert-Placeholders $autoId ($Where + '.automationId') }
    if ($autoId -and $knownAutomationIds -notcontains $autoId) { Add-Check ('success.automationId.known.' + $Where) $false $autoId }
    $expected = [string](Get-Prop $Node 'expected')
    if ($expected) { Assert-Placeholders $expected ($Where + '.expected') }
    $names = Get-Prop $Node 'names'
    if ($null -ne $names) {
        Add-Check ('success.names.array.' + $Where) (Test-StringArray $names) ''
        foreach ($n in @($names)) { if (-not [string]::IsNullOrWhiteSpace([string]$n)) { Assert-Placeholders ([string]$n) ($Where + '.name') } }
    }
    $path = Get-Prop $Node 'path'
    if ($null -ne $path) { Add-Check ('success.path.array.' + $Where) (Test-StringArray $path) '' }
    $groupPath = Get-Prop $Node 'groupPath'
    if ($null -ne $groupPath) { Add-Check ('success.groupPath.array.' + $Where) (Test-StringArray $groupPath) '' }
    if ($type -eq 'menu-opened') {
        Add-Check ('success.menu.keepItemAbsent.' + $Where) ((Get-Prop $Node 'keepItemAbsent') -eq $true) ''
        Add-Check ('success.menu.unverifiedPolicy.' + $Where) ((Get-Prop $Node 'unverifiedPolicy') -eq 'round-nc') ([string](Get-Prop $Node 'unverifiedPolicy'))
    }
    if ($type -eq 'surface-generation') {
        Add-Check ('success.surface.expectedNode.' + $Where) ([string](Get-Prop $Node 'expectedNode') -eq '表面2') ([string](Get-Prop $Node 'expectedNode'))
        Add-Check ('success.surface.runEnabled.' + $Where) ((Get-Prop $Node 'surfaceRunEnabled') -eq $true) ([string](Get-Prop $Node 'surfaceRunEnabled'))
        Add-Check ('success.surface.minCount.' + $Where) ((Get-Prop $Node 'minimumFormalCount') -eq 2) ([string](Get-Prop $Node 'minimumFormalCount'))
    }
}

for ($i = 0; $i -lt $actions.Count; $i++) {
    $a = $actions[$i]
    $intent = [string](Get-Prop $a 'intentId')
    $seq = Get-Prop $a 'seq'
    $where = 'action[' + $i + ']:' + $intent
    Add-Check ('action.intent.present.' + $where) (-not [string]::IsNullOrWhiteSpace($intent)) $intent
    if ($i -lt $intents.Count) { Add-Check ('action.intent.order.' + $where) ($intent -eq $intents[$i]) ('expected=' + $intents[$i] + ' actual=' + $intent) }
    Add-Check ('action.intent.unique.' + $where) (-not $seenIds.ContainsKey($intent)) $intent
    $seenIds[$intent] = $true
    Add-Check ('action.seq.range.' + $where) ($seq -eq ($i + 1)) ([string]$seq)
    Add-Check ('action.seq.unique.' + $where) (-not $seenSeqs.ContainsKey([string]$seq)) ([string]$seq)
    $seenSeqs[[string]$seq] = $true
    Add-Check ('action.phase.' + $where) (-not [string]::IsNullOrWhiteSpace([string](Get-Prop $a 'phase'))) ([string](Get-Prop $a 'phase'))
    $op = [string](Get-Prop $a 'operation')
    Add-Check ('action.operation.' + $where) ($allowedOperations -contains $op) $op
    $timeout = Get-Prop $a 'timeoutMs'
    Add-Check ('action.timeout.' + $where) ($null -ne $timeout -and [int]$timeout -ge 1000 -and [int]$timeout -le 300000) ([string]$timeout)

    $target = Get-Prop $a 'target'
    if ($op -ne 'sendKeys' -or $null -ne $target) {
        Add-Check ('target.present.' + $where) ($null -ne $target) ''
        if ($null -ne $target) {
            $kind = [string](Get-Prop $target 'kind')
            Add-Check ('target.kind.' + $where) ($allowedTargetKinds -contains $kind) $kind
            if ($kind -eq 'element') {
                $scope = [string](Get-Prop $target 'scope')
                Add-Check ('target.scope.' + $where) ($allowedScopes -contains $scope) $scope
                $autoId = [string](Get-Prop $target 'automationId')
                $name = [string](Get-Prop $target 'name')
                $nameContains = [string](Get-Prop $target 'nameContains')
                Add-Check ('target.selector.' + $where) ($autoId -or $name -or $nameContains) ('automationId=' + $autoId + ' name=' + $name + ' nameContains=' + $nameContains)
                if ($autoId) { Add-Check ('target.automationId.known.' + $where) ($knownAutomationIds -contains $autoId) $autoId }
                if ($scope -eq 'page') { Add-Check ('target.pageScope.' + $where) (-not [string]::IsNullOrWhiteSpace([string](Get-Prop $target 'scopeAutomationId'))) '' }
                if ($scope -eq 'dialog') { Add-Check ('target.dialogScope.' + $where) (-not [string]::IsNullOrWhiteSpace([string](Get-Prop $target 'dialogName'))) '' }
            }
            if ($kind -eq 'treeItem') {
                Add-Check ('target.treeName.' + $where) (-not [string]::IsNullOrWhiteSpace([string](Get-Prop $target 'treeName'))) ''
                $path = Get-Prop $target 'path'
                Add-Check ('target.treePath.' + $where) ((Test-StringArray $path) -and @($path).Count -ge 2) ''
            }
        }
    } else {
        Add-Check ('target.absent-for-sendKeys.' + $where) ($null -eq $target) ''
    }

    $value = Get-Prop $a 'value'
    if ($null -ne $value) { Assert-Placeholders ([string]$value) ($where + '.value') }
    if ($op -eq 'setValue') { Add-Check ('action.setValue.hasValue.' + $where) (-not [string]::IsNullOrWhiteSpace([string]$value)) ([string]$value) }
    $restoreFocus = [string](Get-Prop $a 'restoreFocusAutomationId')
    if ($restoreFocus) { Add-Check ('action.restoreFocus.known.' + $where) ($knownAutomationIds -contains $restoreFocus) $restoreFocus }
    if ($op -eq 'sendKeys') {
        $keys = [string](Get-Prop $a 'keys')
        Add-Check ('action.sendKeys.keys.' + $where) ($keys -in @('Ctrl+A', 'Tab', 'Return', 'Escape')) $keys
    }
    if ($op -eq 'toggle') { Add-Check ('action.toggle.ensureChecked.' + $where) ((Get-Prop $a 'ensureChecked') -eq $true) ([string](Get-Prop $a 'ensureChecked')) }

    $fallback = Get-Prop $a 'fallback'
    Add-Check ('action.fallback.array.' + $where) (Test-StringArray $fallback) ''
    foreach ($f in @($fallback)) { if ($allowedFallbacks -notcontains [string]$f) { Add-Check ('action.fallback.known.' + $where) $false ([string]$f) } }

    $event = Get-Prop $a 'event'
    Add-Check ('action.event.present.' + $where) ($null -ne $event) ''
    if ($null -ne $event) {
        Add-Check ('action.event.no-sync-query.' + $where) ((Get-Prop $event 'syncQuery') -eq $false) ([string](Get-Prop $event 'syncQuery'))
        Add-Check ('action.event.newEvent-hard.' + $where) ((Get-Prop $event 'newEvent') -eq 'hard-stop') ([string](Get-Prop $event 'newEvent'))
    }
    $failure = Get-Prop $a 'failure'
    Add-Check ('action.failure.present.' + $where) ($null -ne $failure) ''
    if ($null -ne $failure) {
        Add-Check ('action.failure.global-stop.' + $where) ((Get-Prop $failure 'action') -eq 'global-stop') ([string](Get-Prop $failure 'action'))
        Add-Check ('action.failure.no-retry.' + $where) ((Get-Prop $failure 'retry') -eq $false) ([string](Get-Prop $failure 'retry'))
    }
    Add-Check ('action.capture.boolean.' + $where) ((Get-Prop $a 'capture') -is [bool]) ([string](Get-Prop $a 'capture'))
    Test-SuccessNode (Get-Prop $a 'success') $where
}

# Decision-specific assertions (2026-11-14 coordinator confirmation).
function Get-Action([string]$Id) { return @($actions | Where-Object { (Get-Prop $_ 'intentId') -eq $Id })[0] }
$a1 = Get-Action 'I0007_SELECT_DIM_X'
Add-Check 'decision.I0007.real-keys' ($null -ne $a1 -and (Get-Prop $a1 'operation') -eq 'sendKeys' -and (Get-Prop $a1 'keys') -eq 'Ctrl+A') ''
$a2 = Get-Action 'I0024_FIND_KEEP_FORMAL1_MENU'
Add-Check 'decision.I0024.rightClick' ($null -ne $a2 -and (Get-Prop $a2 'operation') -eq 'rightClick') ([string](Get-Prop $a2 'operation'))
Add-Check 'decision.I0024.round-nc' ($null -ne $a2 -and (Get-Prop (Get-Prop $a2 'success') 'unverifiedPolicy') -eq 'round-nc') ([string](Get-Prop (Get-Prop $a2 'success') 'unverifiedPolicy'))
$a3 = Get-Action 'I0027_GENERATE_FORMAL2_SAME_AUTO'
$s3 = Get-Prop $a3 'success'
Add-Check 'decision.I0027.node-and-enabled' ($null -ne $s3 -and (Get-Prop $s3 'type') -eq 'surface-generation' -and (Get-Prop $s3 'expectedNode') -eq '表面2' -and (Get-Prop $s3 'surfaceRunEnabled') -eq $true) ''
foreach ($id in @('I0021_OPEN_SURFACE', 'I0026_EXPAND_SURFACE_PAGE_ACTIONS')) {
    $x = Get-Action $id
    Add-Check ('decision.' + $id + '.toggle') ($null -ne $x -and (Get-Prop $x 'operation') -eq 'toggle' -and (Get-Prop $x 'ensureChecked') -eq $true) ''
}
foreach ($id in @('I0009_TAB_DIM_Y', 'I0011_TAB_DIM_Z', 'I0014_TAB_SPACING_X', 'I0015_TAB_SPACING_Y', 'I0017_TAB_SPACING_Z', 'I0019_COMMIT_IMPORT_FIELDS', 'I0025_DISMISS_KEEP_SEARCH_MENU')) {
    $x = Get-Action $id
    Add-Check ('decision.' + $id + '.sendKeys') ($null -ne $x -and (Get-Prop $x 'operation') -eq 'sendKeys') ''
}
foreach ($id in @('I0008_SET_DIM_X', 'I0010_SET_DIM_Y', 'I0012_SET_DIM_Z', 'I0013_SET_SPACING_X', 'I0016_SET_SPACING_Y', 'I0018_SET_SPACING_Z')) {
    $x = Get-Action $id
    Add-Check ('decision.' + $id + '.setValue') ($null -ne $x -and (Get-Prop $x 'operation') -eq 'setValue') ''
}
# Frozen caller-intents order: I0013 sets spacing X first (focus stays in dim Z), I0014 tabs to spacing X.
$sx = Get-Action 'I0013_SET_SPACING_X'
$tx = Get-Action 'I0014_TAB_SPACING_X'
Add-Check 'decision.I0013.restore-focus-dimZ' ($null -ne $sx -and [string](Get-Prop $sx 'restoreFocusAutomationId') -eq 'import-dimension-2') ([string](Get-Prop $sx 'restoreFocusAutomationId'))
Add-Check 'decision.I0014.tab-from-dimZ' ($null -ne $tx -and [string](Get-Prop $tx 'fromAutomationId') -eq 'import-dimension-2' -and (Get-Prop (Get-Prop $tx 'success') 'automationId') -eq 'import-spacing-0') ''

$pass = ($errors.Count -eq 0)
$result = [ordered]@{
    at = [DateTime]::UtcNow.ToString('o')
    catalogPath = $catalogFull
    catalogBytes = $bytes.Length
    catalogSha256 = $sha
    actionCount = $actions.Count
    checkCount = $checks.Count
    pass = $pass
    errors = @($errors.ToArray())
    checks = @($checks.ToArray())
}
if ($EvidenceDir) {
    New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
    $outPath = Join-Path $EvidenceDir 'Test-Sec215RealActionCatalog.result.json'
    $result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
    Write-Output ('SEC215_CATALOG_RESULT ' + $outPath)
}
if (-not $pass) { Write-Output ('SEC215_CATALOG_FAIL ' + $errors.Count); exit 1 }
Write-Output 'SEC215_CATALOG_PASS'
exit 0
