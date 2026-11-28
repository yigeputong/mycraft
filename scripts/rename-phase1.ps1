#requires -Version 7.0
<#
.SYNOPSIS
    Mycraft 重构阶段 1：目录搬迁（Move）+ include/CMake 改写（Rewrite）。

.DESCRIPTION
    两个阶段分开跑，因为搬迁是纯重命名、改写是文本替换，混在一起出问题分不清谁的责任。

    Stage Move:
      Engine/                 → mycraft/                （引擎）
      mycraft/                → mycraft-game/           （游戏）
      mycraft/include/Engine/ → mycraft/include/MyCraft/
      mycraft/include/MyCraft/**/*.h → *.hpp           （只动引擎公开头）

    Stage Rewrite（必须在 Move 之后、且 Move 已提交）:
      #include "Engine/foo/Bar.h"  → #include "MyCraft/foo/Bar.hpp"
      add_subdirectory(Engine)     → add_subdirectory(mycraft)
      add_subdirectory(mycraft)    → add_subdirectory(mycraft-game)
      engine-core/net/client/ecs   → mc-core/net/client/ecs
      ${PROJECT_SOURCE_DIR}/mycraft/assets → ${PROJECT_SOURCE_DIR}/mycraft-game/assets

    两个阶段结束后都必须：构建通过 + --selftest --expect 0xaab6108e7bf29c8c 通过。

.PARAMETER Stage
    Move | Rewrite | All（默认 All，依次执行两个阶段）

.PARAMETER Apply
    不加 = dry-run，只打印；加 = 真正执行。

.EXAMPLE
    pwsh -File scripts/rename-phase1.ps1 -Stage Move
    pwsh -File scripts/rename-phase1.ps1 -Stage Move -Apply
#>
[CmdletBinding()]
param(
    [ValidateSet('Move', 'Rewrite', 'All')]
    [string]$Stage = 'All',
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

function Invoke-Git([string[]]$GitArgs) {
    Write-Plan ("git " + ($GitArgs -join ' '))
    if ($Apply) {
        & git @GitArgs
        if ($LASTEXITCODE -ne 0) { throw "git $($GitArgs[0]) failed (exit $LASTEXITCODE)" }
    }
}

function Test-Relative([string]$Relative) { Test-Path (Join-Path $Root $Relative) }

function Move-Dir([string]$From, [string]$To) {
    if (-not (Test-Relative $From)) { throw "缺少源目录：$From" }
    if (Test-Relative $To) { throw "目标已存在：$To" }
    Invoke-Git @('mv', $From, $To)
}

function Assert-CleanTracked {
    $dirty = & git status --porcelain | Where-Object { $_ -notmatch '^\?\?' }
    if ($dirty) {
        throw "工作区有未提交的已跟踪改动，先提交或 stash：`n$($dirty -join "`n")"
    }
}

# ============================================================ Stage Move
function Invoke-StageMove {
    Write-Host "`n== Stage Move：目录与扩展名 ==" -ForegroundColor Green

    # ---------- 预检：全部基于搬迁前的原始布局，不碰中间态 ----------
    if (-not (Test-Relative 'Engine/CMakeLists.txt')) { throw "找不到 Engine/CMakeLists.txt，确认在仓库根执行" }
    if (-not (Test-Relative 'mycraft/CMakeLists.txt')) { throw "找不到 mycraft/CMakeLists.txt" }
    if (-not (Test-Relative 'Engine/include/Engine')) { throw "找不到 Engine/include/Engine" }
    if (Test-Relative 'mycraft-game') { throw "mycraft-game/ 已存在，可能已经搬过" }
    if (Test-Relative '.refactor-tmp-engine') { throw ".refactor-tmp-engine 已存在，上次搬迁可能中断，先手动清理" }

    # ---------- 计划：先全部算出来 ----------
    # 顺序即执行顺序：目录三连搬必须经过临时名，否则 Engine → mycraft 会撞上现存 mycraft/
    $ops = [System.Collections.Generic.List[string[]]]::new()
    $ops.Add(@('mv', 'Engine', '.refactor-tmp-engine'))
    $ops.Add(@('mv', 'mycraft', 'mycraft-game'))
    $ops.Add(@('mv', '.refactor-tmp-engine', 'mycraft'))
    $ops.Add(@('mv', 'mycraft/include/Engine', 'mycraft/include/MyCraft'))

    # 头文件清单从"搬迁前"的真实路径收集，目标路径按"搬迁后"的布局拼
    $engineInclude = Join-Path $Root 'Engine/include/Engine'
    $headers = Get-ChildItem -Path $engineInclude -Recurse -File -Filter *.h
    Write-Host "  引擎公开头 $($headers.Count) 个" -ForegroundColor Cyan

    foreach ($header in $headers) {
        $relDirs = [IO.Path]::GetRelativePath($engineInclude, $header.DirectoryName)
        $relDirs = if ($relDirs -eq '.') { '' } else { $relDirs -replace '\\', '/' }
        $fileName = $header.Name
        $stem = $header.BaseName
        $from = if ($relDirs) { "mycraft/include/MyCraft/$relDirs/$fileName" } else { "mycraft/include/MyCraft/$fileName" }
        $to = if ($relDirs) { "mycraft/include/MyCraft/$relDirs/$stem.hpp" } else { "mycraft/include/MyCraft/$stem.hpp" }
        $ops.Add(@('mv', $from, $to))
    }

    # ---------- 执行：dry-run 与 apply 走同一条计划，不再做条件判断 ----------
    foreach ($op in $ops) { Invoke-Git $op }
}

# ============================================================ Stage Rewrite
function Invoke-ContentRewrite {
    param(
        [string[]]$Include,
        [scriptblock]$Transform,
        [string]$Label
    )

    $files = Get-ChildItem -Path $Root -Recurse -File -Include $Include -ErrorAction SilentlyContinue |
        Where-Object { [IO.Path]::GetRelativePath($Root, $_.FullName) -notmatch '^(build|\.git|\.vs|out)/' }

    $touched = 0
    foreach ($file in $files) {
        $original = Get-Content -LiteralPath $file.FullName -Raw
        if ($null -eq $original) { continue }
        $rewritten = & $Transform $original
        if ($rewritten -ne $original) {
            $touched++
            if ($Apply) { [IO.File]::WriteAllText($file.FullName, $rewritten) }
        }
    }
    Write-Host "  $Label -> $touched file(s)" -ForegroundColor Cyan
    $script:Changed += $touched
}

function Invoke-StageRewrite {
    Write-Host "`n== Stage Rewrite：#include 与 CMake ==" -ForegroundColor Green
    if (-not (Test-Relative 'mycraft/include/MyCraft')) {
        throw "还没搬迁（找不到 mycraft/include/MyCraft）。先跑 -Stage Move -Apply 并提交。"
    }

    Invoke-ContentRewrite -Include @('*.cpp', '*.h', '*.hpp', '*.inl') -Label '#include 路径' -Transform {
        param($text)
        $text -replace '(?<=["<])Engine/([^">]+?)\.h(?=[">])', 'MyCraft/$1.hpp'
    }

    Invoke-ContentRewrite -Include @('CMakeLists.txt') -Label 'CMake' -Transform {
        param($text)
        $out = $text
        # 顺序重要：先处理 mycraft（游戏），再把 Engine 换成 mycraft
        $out = $out -replace 'add_subdirectory\(mycraft\)', 'add_subdirectory(mycraft-game)'
        $out = $out -replace 'add_subdirectory\(Engine\)', 'add_subdirectory(mycraft)'
        $out = $out -replace '\bengine-(core|net|client|ecs)\b', 'mc-$1'
        $out = $out -replace '[/\\]Engine[/\\]include', '/mycraft/include'
        $out = $out -replace '\$\{PROJECT_SOURCE_DIR\}/mycraft/assets', '${PROJECT_SOURCE_DIR}/mycraft-game/assets'
        $out
    }

    Invoke-ContentRewrite -Include @('*.gradle') -Label 'Gradle assets 路径' -Transform {
        param($text)
        $text -replace '\.\./\.\./mycraft/assets', '../../mycraft-game/assets'
    }

    Invoke-ContentRewrite -Include @('.clangd', '.clang-tidy') -Label 'clangd/clang-tidy 过滤器' -Transform {
        param($text)
        $text -replace '\bEngine\|mycraft\b', 'mycraft|mycraft-game'
    }
}

# ============================================================ main
Write-Host "== Mycraft 重构阶段 1（Stage=$Stage, Apply=$Apply）==" -ForegroundColor Green
if (-not (Test-Relative 'Engine/CMakeLists.txt') -and -not (Test-Relative 'mycraft-game/CMakeLists.txt')) {
    throw "不是预期的仓库根：$Root"
}

Push-Location $Root
try {
    if ($Apply) {
        Assert-CleanTracked
        $backup = 'backup/pre-refactor-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
        Invoke-Git @('branch', $backup)
        Write-Host "  备份分支：$backup" -ForegroundColor Yellow
    }

    if ($Stage -in @('Move', 'All')) { Invoke-StageMove }
    if ($Stage -in @('Rewrite', 'All')) { Invoke-StageRewrite }

    Write-Host "`n== 完成（$script:Changed 个变更点）==" -ForegroundColor Green
    if (-not $Apply) {
        Write-Host "  dry-run，加 -Apply 执行。" -ForegroundColor Yellow
    } else {
        Write-Host "  下一步：构建 + --selftest --expect 0xaab6108e7bf29c8c" -ForegroundColor Cyan
    }
}
finally {
    Pop-Location
}