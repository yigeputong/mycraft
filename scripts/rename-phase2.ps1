#requires -Version 7.0
<#
.SYNOPSIS
    Mycraft 重构阶段 2A：命名空间全量压平到 mc::。

.DESCRIPTION
    目标形态：
      Eng                      → mc
      Eng::tool                → mc
      Eng::service             → mc
      Eng::ecs                 → mc
      Eng::client              → mc
      Eng::service::rhi        → mc（嵌套 namespace rhi { ... } 块被拆掉，类型直接进 mc）

    做法：
      1. IRenderService.hpp 里嵌套的 namespace rhi 块（含其配对花括号）整段拆除；
      2. namespace 声明改名；
      3. 所有限定引用 Eng::xxx:: 与残留 rhi:: 一并改写。

    本阶段不改标识符大小写、不改单例、不动目录结构。

.PARAMETER Apply
    不加 = dry-run，只打印统计；加 = 真正写入。
#>
[CmdletBinding()]
param(
    [switch]$Apply,
    [string]$Root = (Get-Location).Path
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:Changed = 0

function Write-Plan([string]$Line) {
    Write-Host "  $Line"
    $script:Changed++
}

function Get-SourceFiles {
    Get-ChildItem -Path $Root -Recurse -File -Include *.cpp, *.hpp, *.h, *.inl -ErrorAction SilentlyContinue |
        Where-Object { [IO.Path]::GetRelativePath($Root, $_.FullName) -notmatch '^(build|\.git|\.vs|out)/' }
}

# 拆掉指定 namespace 块：删开头的 "namespace X {" 行与其配对的 "}" 行
function Remove-NamespaceBlock {
    param(
        [string]$Path,
        [string]$Name
    )

    $lines = [System.Collections.Generic.List[string]]([IO.File]::ReadAllLines($Path))
    $openIndex = -1
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match ('^\s*namespace\s+' + [regex]::Escape($Name) + '\s*\{\s*$')) {
            $openIndex = $i
            break
        }
    }
    if ($openIndex -lt 0) { return $false }

    $depth = 0
    $closeIndex = -1
    for ($i = $openIndex; $i -lt $lines.Count -and $closeIndex -lt 0; $i++) {
        foreach ($ch in $lines[$i].ToCharArray()) {
            if ($ch -eq '{') { $depth++ }
            elseif ($ch -eq '}') {
                $depth--
                if ($depth -eq 0) { $closeIndex = $i; break }
            }
        }
    }
    if ($closeIndex -lt 0) { throw "$Path：namespace $Name 的配对花括号没找到，停止" }

    if ($Apply) {
        $lines.RemoveAt($closeIndex)
        $lines.RemoveAt($openIndex)
        [IO.File]::WriteAllLines($Path, $lines)
    }
    return $true
}

function Rewrite-File {
    param(
        [string]$Path,
        [scriptblock]$Transform,
        [string]$Label
    )

    $original = [IO.File]::ReadAllText($Path)
    $rewritten = & $Transform $original
    if ($rewritten -ne $original) {
        $script:Changed++
        if ($Apply) { [IO.File]::WriteAllText($Path, $rewritten) }
        return $true
    }
    return $false
}

# ============================================================ main
Write-Host "== Mycraft 阶段 2A：命名空间压平到 mc（Apply=$Apply）==" -ForegroundColor Green

if (-not (Test-Path (Join-Path $Root 'mycraft/include/MyCraft'))) {
    throw "找不到 mycraft/include/MyCraft，先完成阶段 1"
}

$files = Get-SourceFiles
Write-Host "  扫描 $($files.Count) 个源文件" -ForegroundColor Cyan

# ---------- 1) 拆掉 IRenderService.hpp 里的 namespace rhi ----------
$rhiHeader = Join-Path $Root 'mycraft/include/MyCraft/service/IRenderService.hpp'
if (-not (Test-Path $rhiHeader)) { throw "找不到 $rhiHeader" }

if (Remove-NamespaceBlock -Path $rhiHeader -Name 'rhi') {
    Write-Plan "拆掉 namespace rhi 块: service/IRenderService.hpp"
} else {
    Write-Host "  IRenderService.hpp 里已经没有 namespace rhi（可能已处理过）" -ForegroundColor Yellow
}

# ---------- 2) 扫描并改写 ----------
$touched = 0
foreach ($file in $files) {
    $did = Rewrite-File -Path $file.FullName -Label 'namespace' -Transform {
        param($text)
        $out = $text

        # 命名空间声明（多级 → mc）
        $out = $out -replace '\bnamespace\s+Eng::tool\b', 'namespace mc'
        $out = $out -replace '\bnamespace\s+Eng::service\b', 'namespace mc'
        $out = $out -replace '\bnamespace\s+Eng::ecs\b', 'namespace mc'
        $out = $out -replace '\bnamespace\s+Eng::client\b', 'namespace mc'
        $out = $out -replace '\bnamespace\s+Eng\b', 'namespace mc'

        # 限定引用（长的先换，避免 Eng 先被吃掉）
        $out = $out -replace '\bEng::tool::', 'mc::'
        $out = $out -replace '\bEng::service::rhi::', 'mc::'
        $out = $out -replace '\bEng::service::', 'mc::'
        $out = $out -replace '\bEng::ecs::', 'mc::'
        $out = $out -replace '\bEng::client::', 'mc::'
        $out = $out -replace '\bEng::', 'mc::'

        # rhi 块已经拆掉，残留的 rhi:: 限定也要去掉
        $out = $out -replace '\brhi::', ''

        $out
    }
    if ($did) { $touched++ }
}

Write-Host "  改写文件 $touched 个" -ForegroundColor Cyan

# ---------- 3) 残留自检 ----------
$leftovers = @()
foreach ($file in $files) {
    $text = [IO.File]::ReadAllText($file.FullName)
    if ($text -match '\bEng\b') {
        $leftovers += [PSPath]::new($file.FullName)
    }
}
if ($leftovers.Count -gt 0) {
    Write-Host "  警告：仍有文件包含 Eng 标识：$($leftovers.Count) 个" -ForegroundColor Yellow
    $leftovers | Select-Object -First 10 | ForEach-Object { Write-Host "    $($_.Path)" }
}

Write-Host "`n== 完成（$script:Changed 个变更点）==" -ForegroundColor Green
if (-not $Apply) {
    Write-Host "  dry-run，加 -Apply 执行。" -ForegroundColor Yellow
} else {
    Write-Host "  下一步：重新构建 + --selftest --expect 0xaab6108e7bf29c8c" -ForegroundColor Cyan
}