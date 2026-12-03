#requires -Version 7.0
<#
.SYNOPSIS
    MVVCVTK 仓内卫生只读检查。

.DESCRIPTION
    只读、零副作用：不写入、不删除、不格式化任何文件，只输出违规清单与汇总，并用退出码表达结果。

    检查项：
      1) 编码与换行：UTF-8 BOM、同文件混用 CRLF/LF、行尾空白；
      2) 挤压单行：新增 C/C++/CUDA 代码中的单行多语句挤压（`){...;}`、`noexcept{...;}`、
         函数体/控制块单行挤压等）；
      3) 生产仓防测试耦合红线：
         - MVVCVTK/ 下新增 *ForTest* / *ForTesting* / *TestState* / *TestAccess* /
           *TestHook* / *TestProbe* / *TestingProbe* / *DemandProbe* 标识；
         - MVVCVTK/ 的 CMakeLists.txt 新增 MVVCVTK_BUILD_TESTING 测试宏注入；
         - test/QtHost/Manual/ 下新增 --stage 阶段验证 CLI 开关或 *ForTest* / *ForTesting* /
           *Probe* 侵入埋点。

    模式：
      - 默认（增量）：检查未提交/已暂存变更（相对 HEAD）的新增/修改行；未跟踪文件按全文新增。
      - -DiffBase <ref>：检查相对指定基线的新增/修改行（同样附带未跟踪文件）。
      - -Paths <path[]>：对指定文件做全文检查（不受跟踪状态限制，便于自测与定向核查）。
      - -FullScan：只读盘点全部 Git 跟踪文本文件，按规则汇总存量违规（每规则默认只列前 10 条示例）。

    注意：默认增量模式只包含非忽略的未跟踪文件（git ls-files --others --exclude-standard）；
    被 .gitignore 忽略的本地规范文件（如 md/development/*.md）不进入默认增量与全仓盘点，
    需要时用 -Paths 显式检查。

    退出码：
      0 无违规，或存在违规但未指定 -FailOnViolation（仅报告）；
      1 存在违规且指定了 -FailOnViolation；
      2 运行错误（不在 Git 仓库、路径不存在、参数冲突等）。

    约定：
      - 第三方目录 third_party/、external/、extern/ 与 reference/libtomo/ 不参与检查；
      - 行级规则在增量模式只针对新增行；文件级规则（BOM、混合换行）针对本次触及文件的当前内容；
      - 路径前缀规则按路径段匹配（如 MVVCVTK/ 段），使 out/tmp/ 下的自测样本可走同一套规则。

.PARAMETER FullScan
    全仓盘点模式：只读扫描全部 Git 跟踪文本文件并汇总存量违规。

.PARAMETER DiffBase
    增量基线的 Git 引用；省略时默认相对 HEAD。

.PARAMETER Paths
    定向检查的文件路径（可绝对或相对仓库根）；全文检查。

.PARAMETER FailOnViolation
    存在违规时返回退出码 1。

.EXAMPLE
    ./tools/Test-RepoHygiene.ps1
    检查当前未提交/暂存变更。

.EXAMPLE
    ./tools/Test-RepoHygiene.ps1 -DiffBase origin/master
    检查相对 origin/master 的新增/修改行。

.EXAMPLE
    ./tools/Test-RepoHygiene.ps1 -Paths MVVCVTK/src/Host/VtkAppHostSession.cpp -FailOnViolation

.EXAMPLE
    ./tools/Test-RepoHygiene.ps1 -FullScan -FailOnViolation
#>
[CmdletBinding()]
param(
    [switch]$FullScan,
    [string]$DiffBase,
    [string[]]$Paths,
    [switch]$FailOnViolation
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:RepoRoot = $null
$script:Violations = [System.Collections.Generic.List[object]]::new()
$script:ScannedFiles = [System.Collections.Generic.List[string]]::new()

$script:TextExtensions = @(
    '.h', '.hpp', '.hxx', '.c', '.cc', '.cpp', '.cxx', '.cu', '.cuh',
    '.cmake', '.in', '.ps1', '.psm1', '.psd1', '.md', '.txt', '.json',
    '.yml', '.yaml', '.py', '.cs'
)
$script:TextFileNames = @('.gitignore', '.gitattributes', '.editorconfig', '.clang-format')
$script:CodeExtensions = @('.h', '.hpp', '.hxx', '.c', '.cc', '.cpp', '.cxx', '.cu', '.cuh')

$script:NonProjectRegex = [regex]::new(
    '(^|/)(third_party|external|extern|reference/libtomo)/',
    [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
$script:RegexMvvcvtk = [regex]::new(
    '(^|/)MVVCVTK/',
    [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
$script:RegexMvvcvtkCmake = [regex]::new(
    '(^|/)MVVCVTK/(?:.+)?CMakeLists\.txt$',
    [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
$script:RegexManual = [regex]::new(
    '(^|/)test/QtHost/Manual/',
    [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
# 生产目录不把裸 *Probe* 当作测试耦合（ProbePoint/ProbePosition 等是正常几何业务名）；
# 手测端仍按 *Probe* 收紧，覆盖历史 --stage/Probe 埋点。
$script:RegexProdTestIdent = [regex]::new(
    '\b[A-Za-z0-9_]*(?:ForTest|ForTesting|TestState|TestAccess|TestHook|TestProbe|TestingProbe|DemandProbe)[A-Za-z0-9_]*\b',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexManualHookIdent = [regex]::new(
    '\b[A-Za-z0-9_]*(?:ForTest|ForTesting|TestState|TestAccess|Probe)[A-Za-z0-9_]*\b',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexStringLit = [regex]::new(
    '"(?:\\.|[^"\\])*"',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexCharLit = [regex]::new(
    "'(?:\\.|[^'\\])*'",
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexLineComment = [regex]::new(
    '//.*$',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexBlockComment = [regex]::new(
    '/\*.*?\*/',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexHashComment = [regex]::new(
    '#.*$',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexBraceNoSpace = [regex]::new(
    '(\)|\]|noexcept|else|do)\{[^}]*;[^}]*\}',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexControlSqueeze = [regex]::new(
    '\b(if|for|while|switch|else|do|catch|try)\b[^{};]*\{[^}]*;[^}]*\}',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
# 与 .clang-format（AllowShortLambdasOnASingleLine: Inline）对齐：
# 带正常空格、{...} 内仅 1 个分号的单语句内联 lambda 不算挤压；
# `{` 前必须有空白，避免放过 `){...;}` 等无空格挤压。
$script:RegexInlineShortLambda = [regex]::new(
    '\[[^\]]*\]\s*(?:\([^)]*\))?\s*(?:mutable\s*)?(?:noexcept\s*)?(?:->\s*[^{]+)?\s+\{\s*[^{};]+;\s*\}',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)
$script:RegexHunk = [regex]::new(
    '^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@',
    [System.Text.RegularExpressions.RegexOptions]::Compiled)

function Get-RepoRoot {
    $start = Split-Path -Parent $PSScriptRoot
    $output = & git -C $start rev-parse --show-toplevel 2>$null
    if ($LASTEXITCODE -ne 0 -or -not $output) {
        throw "无法定位 Git 仓库根：从 $start 执行 git rev-parse --show-toplevel 失败。"
    }
    return ([string]$output).Trim()
}

function Get-RelPath([string]$fullPath) {
    $rootFull = [System.IO.Path]::GetFullPath($script:RepoRoot).TrimEnd('\', '/')
    $full = [System.IO.Path]::GetFullPath($fullPath)
    if ($full.StartsWith($rootFull, [System.StringComparison]::OrdinalIgnoreCase)) {
        return ($full.Substring($rootFull.Length).TrimStart('\', '/') -replace '\\', '/')
    }
    return ($full -replace '\\', '/')
}

function Test-TextCandidate([string]$relPath) {
    if ($script:NonProjectRegex.IsMatch($relPath)) {
        return $false
    }
    $name = [System.IO.Path]::GetFileName($relPath)
    if ($script:TextFileNames -contains $name.ToLowerInvariant()) {
        return $true
    }
    $ext = [System.IO.Path]::GetExtension($relPath).ToLowerInvariant()
    return ($script:TextExtensions -contains $ext)
}

function Get-FileKind([string]$relPath) {
    $name = [System.IO.Path]::GetFileName($relPath)
    if ($name -ieq 'CMakeLists.txt') {
        return 'cmake'
    }
    $ext = [System.IO.Path]::GetExtension($relPath).ToLowerInvariant()
    if ($script:CodeExtensions -contains $ext) {
        return 'code'
    }
    switch ($ext) {
        '.cmake' { return 'cmake' }
        '.ps1' { return 'script' }
        '.psm1' { return 'script' }
        '.psd1' { return 'script' }
        '.md' { return 'doc' }
        default { return 'text' }
    }
}

function Add-Violation([string]$rule, [string]$relPath, [int]$line, [string]$message) {
    $script:Violations.Add([pscustomobject]@{
        Rule    = $rule
        Path    = $relPath
        Line    = $line
        Message = $message
    })
}

function Get-CodeSanitized([string]$text) {
    $body = $script:RegexStringLit.Replace($text, '""')
    $body = $script:RegexCharLit.Replace($body, "''")
    $body = $script:RegexBlockComment.Replace($body, '')
    $body = $script:RegexLineComment.Replace($body, '')
    return $body
}

function Remove-ForHeader([string]$text) {
    $trimmed = $text.TrimStart()
    if (-not $trimmed.StartsWith('for')) {
        return $text
    }
    if ($trimmed.Length -le 3) {
        return $text
    }
    $next = $trimmed[3]
    if (-not [char]::IsWhiteSpace($next) -and $next -ne '(') {
        return $text
    }
    $open = $text.IndexOf('(')
    if ($open -lt 0) {
        return $text
    }
    $depth = 0
    for ($i = $open; $i -lt $text.Length; $i++) {
        $c = $text[$i]
        if ($c -eq '(') {
            $depth++
        }
        elseif ($c -eq ')') {
            $depth--
            if ($depth -eq 0) {
                return $text.Substring(0, $open) + 'for()' + $text.Substring($i + 1)
            }
        }
    }
    return $text
}

function Test-Squeezed([string]$text) {
    $trimmed = $text.Trim()
    if (-not $trimmed) {
        return $false
    }
    if ($trimmed.StartsWith('#')) {
        return $false
    }
    $body = Get-CodeSanitized $text
    $body = Remove-ForHeader $body
    # 合法单语句内联短 lambda 以占位符参与分号统计，与 clang-format 的 Inline 口径一致。
    $lambdaNormalized = $script:RegexInlineShortLambda.Replace($body, 'lambda()')
    $semicolons = 0
    foreach ($ch in $lambdaNormalized.ToCharArray()) {
        if ($ch -eq ';') {
            $semicolons++
        }
    }
    if ($semicolons -ge 2) {
        return $true
    }
    if ($script:RegexBraceNoSpace.IsMatch($body)) {
        return $true
    }
    return $script:RegexControlSqueeze.IsMatch($body)
}

function Scan-File([string]$relPath, $AddedLines) {
    $fullPath = [System.IO.Path]::Combine(
        $script:RepoRoot,
        ($relPath -replace '/', [System.IO.Path]::DirectorySeparatorChar))
    if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
        return
    }
    $bytes = [System.IO.File]::ReadAllBytes($fullPath)
    if ($bytes.Length -eq 0) {
        return
    }
    $probe = [Math]::Min($bytes.Length, 8192)
    for ($i = 0; $i -lt $probe; $i++) {
        if ($bytes[$i] -eq 0) {
            return
        }
    }
    $script:ScannedFiles.Add($relPath)

    if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
        Add-Violation 'ENC-BOM' $relPath 1 '文件带 UTF-8 BOM，应保存为 UTF-8 无 BOM。'
    }

    $crlf = 0
    $lf = 0
    $cr = 0
    for ($i = 0; $i -lt $bytes.Length; $i++) {
        if ($bytes[$i] -eq 13) {
            if (($i + 1) -lt $bytes.Length -and $bytes[$i + 1] -eq 10) {
                $crlf++
                $i++
            }
            else {
                $cr++
            }
        }
        elseif ($bytes[$i] -eq 10) {
            $lf++
        }
    }
    if (($crlf -gt 0 -and $lf -gt 0) -or ($cr -gt 0 -and ($crlf -gt 0 -or $lf -gt 0))) {
        Add-Violation 'ENC-MIXED-EOL' $relPath 0 "同一文件混用换行：CRLF=$crlf，LF=$lf，CR=$cr。"
    }

    $kind = Get-FileKind $relPath
    $isCode = ($kind -eq 'code')
    $inMvvcvtk = $script:RegexMvvcvtk.IsMatch($relPath)
    $isMvvcvtkCmake = $script:RegexMvvcvtkCmake.IsMatch($relPath)
    $inManual = $script:RegexManual.IsMatch($relPath)

    $lines = [System.IO.File]::ReadAllLines($fullPath)
    for ($index = 0; $index -lt $lines.Length; $index++) {
        $lineNo = $index + 1
        if ($null -ne $AddedLines -and -not $AddedLines.Contains($lineNo)) {
            continue
        }
        $text = $lines[$index]

        if ($text -match '[ \t]+$') {
            Add-Violation 'WS-TRAILING' $relPath $lineNo '行尾存在空白字符。'
        }

        if ($isCode) {
            if (Test-Squeezed $text) {
                Add-Violation 'STMT-SQUEEZE' $relPath $lineNo '单行挤压：多条语句或函数/控制块单行挤压，应正常换行。'
            }
            if ($inMvvcvtk -and $script:RegexProdTestIdent.IsMatch((Get-CodeSanitized $text))) {
                Add-Violation 'COUPLE-FORTEST' $relPath $lineNo 'MVVCVTK/ 生产代码新增 *ForTest*/*ForTesting*/*TestState*/*TestAccess*/*TestHook*/*TestProbe*/*TestingProbe*/*DemandProbe* 标识；测试探针必须外置到 test/ 或私有窄契约。'
            }
        }
        elseif ($kind -eq 'cmake') {
            $sanitized = $script:RegexHashComment.Replace($text, '')
            if ($inMvvcvtk -and $script:RegexProdTestIdent.IsMatch($sanitized)) {
                Add-Violation 'COUPLE-FORTEST' $relPath $lineNo 'MVVCVTK/ 生产 CMake 新增 *ForTest*/*ForTesting*/*TestState*/*TestAccess*/*TestHook*/*TestProbe*/*TestingProbe*/*DemandProbe* 标识；测试目标必须外置到 test/。'
            }
            if ($isMvvcvtkCmake -and $text -match 'MVVCVTK_BUILD_TESTING') {
                Add-Violation 'COUPLE-CMAKE-TESTING' $relPath $lineNo 'MVVCVTK/ 的 CMakeLists.txt 新增 MVVCVTK_BUILD_TESTING 注入；禁止把测试宏/编译定义写进生产 target。'
            }
        }

        if ($inManual) {
            if ($text -match '--stage') {
                Add-Violation 'COUPLE-STAGE' $relPath $lineNo 'test/QtHost/Manual/ 新增 --stage 阶段验证 CLI 开关；阶段验证应外置或按 TESTING.md 第 7.7 节删除。'
            }
            if ($script:RegexManualHookIdent.IsMatch($text)) {
                Add-Violation 'COUPLE-MANUAL-HOOK' $relPath $lineNo 'test/QtHost/Manual/ 新增 *ForTest*/*ForTesting*/*TestState*/*TestAccess*/*Probe* 侵入埋点；测试钩子必须走公共入口或私有窄契约。'
            }
        }
    }
}

function Get-DiffTargets([string[]]$diffArgs) {
    $targets = @{}
    $diffOutput = & git -C $script:RepoRoot -c core.quotepath=false diff --unified=0 --no-color --no-ext-diff --no-textconv @diffArgs -- 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "git diff $($diffArgs -join ' ') 失败：$diffOutput"
    }
    $current = $null
    foreach ($raw in $diffOutput) {
        $line = [string]$raw
        if ($line.StartsWith('+++ ')) {
            $candidate = $line.Substring(4).Trim()
            if ($candidate -eq '/dev/null') {
                $current = $null
            }
            elseif ($candidate.StartsWith('b/')) {
                $current = $candidate.Substring(2) -replace '\\', '/'
                if (-not $targets.ContainsKey($current)) {
                    $targets[$current] = [System.Collections.Generic.HashSet[int]]::new()
                }
            }
            else {
                $current = $candidate -replace '\\', '/'
                if (-not $targets.ContainsKey($current)) {
                    $targets[$current] = [System.Collections.Generic.HashSet[int]]::new()
                }
            }
            continue
        }
        if ($null -eq $current) {
            continue
        }
        if ($script:RegexHunk.IsMatch($line)) {
            $start = [int]$script:RegexHunk.Match($line).Groups[1].Value
            $countGroup = $script:RegexHunk.Match($line).Groups[2]
            $count = if ($countGroup.Success) { [int]$countGroup.Value } else { 1 }
            for ($n = $start; $n -lt ($start + $count); $n++) {
                [void]$targets[$current].Add($n)
            }
        }
    }
    return $targets
}

function Add-UntrackedTargets([hashtable]$targets) {
    $output = & git -C $script:RepoRoot -c core.quotepath=false ls-files --others --exclude-standard -z 2>$null
    if ($LASTEXITCODE -ne 0) {
        throw 'git ls-files --others --exclude-standard 失败。'
    }
    foreach ($entry in (([string]$output) -split "`0")) {
        if (-not $entry) {
            continue
        }
        $rel = $entry -replace '\\', '/'
        $targets[$rel] = $null
    }
}

function Format-Violation($violation) {
    $location = if ($violation.Line -gt 0) { "$($violation.Path):$($violation.Line)" } else { $violation.Path }
    return ("[{0}] {1}  {2}" -f $violation.Rule, $location, $violation.Message)
}

try {
    $script:RepoRoot = Get-RepoRoot

    if ($Paths -and ($FullScan -or $DiffBase)) {
        throw '参数冲突：-Paths 不能与 -FullScan 或 -DiffBase 同时使用。'
    }
    if ($FullScan -and $DiffBase) {
        throw '参数冲突：-FullScan 不能与 -DiffBase 同时使用。'
    }

    $targets = @{}
    if ($Paths) {
        $modeLabel = '定向路径（全文）'
        foreach ($p in $Paths) {
            $full = if ([System.IO.Path]::IsPathRooted($p)) { $p } else { [System.IO.Path]::Combine($script:RepoRoot, $p) }
            if (-not (Test-Path -LiteralPath $full)) {
                throw "路径不存在：$p"
            }
            if (Test-Path -LiteralPath $full -PathType Container) {
                throw "仅支持文件路径：$p"
            }
            $targets[(Get-RelPath $full)] = $null
        }
    }
    elseif ($FullScan) {
        $modeLabel = '全仓盘点（仅 Git 跟踪文本文件）'
        $output = & git -C $script:RepoRoot -c core.quotepath=false ls-files -z 2>$null
        if ($LASTEXITCODE -ne 0) {
            throw 'git ls-files 失败。'
        }
        foreach ($entry in (([string]$output) -split "`0")) {
            if (-not $entry) {
                continue
            }
            $rel = $entry -replace '\\', '/'
            if (Test-TextCandidate $rel) {
                $targets[$rel] = $null
            }
        }
    }
    else {
        if ($DiffBase) {
            $verified = & git -C $script:RepoRoot rev-parse --verify --quiet "$DiffBase^{commit}" 2>$null
            if ($LASTEXITCODE -ne 0 -or -not $verified) {
                throw "无效的 DiffBase 引用：$DiffBase"
            }
            $modeLabel = "增量（相对 $DiffBase）"
            $targets = Get-DiffTargets @($DiffBase)
        }
        else {
            $modeLabel = '增量（相对 HEAD，含暂存与未提交）'
            $targets = Get-DiffTargets @('HEAD')
        }
        Add-UntrackedTargets $targets
    }

    foreach ($rel in ($targets.Keys | Sort-Object)) {
        if (-not (Test-TextCandidate $rel)) {
            continue
        }
        Scan-File $rel $targets[$rel]
    }

    $byRule = $script:Violations | Group-Object Rule | Sort-Object Name

    if ($script:Violations.Count -gt 0) {
        if ($FullScan) {
            foreach ($group in $byRule) {
                Write-Output ("[{0}] 共 {1} 处（示例最多 10 条）" -f $group.Name, $group.Count)
                $shown = 0
                foreach ($item in $group.Group) {
                    if ($shown -ge 10) {
                        Write-Output ("  … 其余 {0} 条仅计入汇总" -f ($group.Count - 10))
                        break
                    }
                    Write-Output ('  ' + (Format-Violation $item))
                    $shown++
                }
            }
        }
        else {
            foreach ($item in $script:Violations) {
                Write-Output (Format-Violation $item)
            }
        }
    }

    Write-Output ''
    Write-Output ("仓库根：{0}" -f $script:RepoRoot)
    Write-Output ("模式：{0}" -f $modeLabel)
    Write-Output ("检查文件：{0}；违规合计：{1}" -f $script:ScannedFiles.Count, $script:Violations.Count)
    foreach ($group in $byRule) {
        Write-Output ("  {0}: {1}" -f $group.Name, $group.Count)
    }
    if ($script:Violations.Count -eq 0) {
        Write-Output '未发现违规。'
    }

    if ($FailOnViolation -and $script:Violations.Count -gt 0) {
        exit 1
    }
    exit 0
}
catch {
    [Console]::Error.WriteLine(("Test-RepoHygiene 运行错误：{0}" -f $_.Exception.Message))
    exit 2
}
