#requires -version 7
<#
.SYNOPSIS
  本项目 clang-tidy 统一入口：单文件复核 / 全量基线。
.DESCRIPTION
  单文件模式（-File）从 build/clang/compile_commands.json 过滤出 RelWithDebInfo 条目，
  生成/复用 build/tidy-db/compile_commands.json 后再 clang-tidy -p build/tidy-db。
  这样做的原因：build/clang 的库是多配置的（Debug + RelWithDebInfo），首条是无 PCH 的 Debug，
  直接用 -p build/clang 会先撞 "PCH file ... not found"。
  全量模式（-Full）用 build/iwyu（PCH 关闭）跑 46 个非测试 .cpp，写 build/tidy-baseline.txt。
.EXAMPLE
  scripts/tidy.ps1 -File mycraft/src/gltf.cpp
  scripts/tidy.ps1 -Full
#>
[CmdletBinding()]
param(
    [string]$File,
    [switch]$Full,
    [switch]$RefreshDb
)

$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$clangDb = "build/clang/compile_commands.json"
$tidyDbDir = "build/tidy-db"
$tidyDb = "$tidyDbDir/compile_commands.json"

function New-TidyDb {
    if (-not (Test-Path $clangDb)) { throw "缺少 $clangDb，先配置并构建 build/clang" }
    $all = Get-Content $clangDb -Raw | ConvertFrom-Json
    $seen = @{}
    $kept = New-Object System.Collections.ArrayList
    foreach ($e in $all) {
        if ($e.command -notmatch "RelWithDebInfo") { continue }
        if ($seen.ContainsKey($e.file)) { continue }
        $seen[$e.file] = $true
        [void]$kept.Add($e)
    }
    if ($kept.Count -eq 0) { throw "过滤后没有 RelWithDebInfo 条目，检查 build/clang 配置" }
    New-Item -ItemType Directory -Force $tidyDbDir | Out-Null
    $kept | ConvertTo-Json -Depth 8 | Set-Content -Encoding utf8 $tidyDb
    "tidy-db: $($kept.Count) 条（原库 $($all.Count) 条）"
}

function Ensure-TidyDb {
    $stale = -not (Test-Path $tidyDb)
    if (-not $stale) {
        $stale = (Get-Item $clangDb).LastWriteTime -gt (Get-Item $tidyDb).LastWriteTime
    }
    if ($RefreshDb -or $stale) { New-TidyDb } else { "tidy-db: 复用 $tidyDb" }
}

function Get-DiagCount([string[]]$lines) {
    @($lines | Select-String -Pattern "warning:|error:").Count
}

if ($File) {
    if (-not (Test-Path $File)) { throw "文件不存在：$File" }
    Ensure-TidyDb
    $out = clang-tidy -p $tidyDbDir $File 2>&1
    $code = $LASTEXITCODE
    $out | ForEach-Object { $_.ToString() }
    $hits = Get-DiagCount $out
    ""
    "RESULT file=$File exit=$code hits=$hits"
    exit $code
}

if ($Full) {
    New-Item -ItemType Directory -Force build/tb8 | Out-Null
    if (Test-Path build/tidy-baseline.txt) {
        Copy-Item build/tidy-baseline.txt build/tidy-baseline-r7.txt -Force
    }
    # git 的 "**/" 不匹配零层目录，mycraft-game/src 下的顶层 .cpp 要再单独列一遍。
    $files = @(git ls-files "mycraft/src/*.cpp" "mycraft/src/**/*.cpp" "mycraft-game/src/*.cpp" "mycraft-game/src/**/*.cpp")
    $rows = New-Object System.Collections.ArrayList
    $checks = @{}
    $total = 0
    $start = Get-Date
    foreach ($p in $files) {
        $log = "build/tb8/" + ($p -replace "[\\/]", "_") + ".log"
        $o = clang-tidy -p build/iwyu $p 2>&1
        $code = $LASTEXITCODE
        $o | Set-Content $log
        $diag = @($o | Select-String -Pattern "warning:|error:")
        [void]$rows.Add([pscustomobject]@{ File = $p; Exit = $code; Hits = $diag.Count })
        $total += $diag.Count
        foreach ($d in $diag) {
            if ($d.Line -match "\[([A-Za-z0-9_.\-]+)") {
                $k = $Matches[1]
                if (-not $checks.ContainsKey($k)) { $checks[$k] = 0 }
                $checks[$k] = $checks[$k] + 1
            }
        }
    }
    $elapsed = [math]::Round(((Get-Date) - $start).TotalSeconds, 1)
    $out = New-Object System.Collections.ArrayList
    [void]$out.Add("# clang-tidy 基线（scripts/tidy.ps1 -Full，clang-tidy -p build/iwyu <file>，PCH 关闭）")
    [void]$out.Add("")
    [void]$out.Add("生成时间：$(Get-Date -Format "yyyy-MM-dd HH:mm")；文件数：$($files.Count)；耗时：$elapsed s")
    [void]$out.Add("")
    [void]$out.Add("## 每个文件")
    [void]$out.Add("")
    [void]$out.Add("| 文件 | exit | 命中 |")
    [void]$out.Add("|---|---|---|")
    foreach ($r in $rows) { [void]$out.Add("| $($r.File) | $($r.Exit) | $($r.Hits) |") }
    [void]$out.Add("")
    [void]$out.Add("## 总计")
    [void]$out.Add("")
    $bad = @($rows | Where-Object { $_.Hits -gt 0 })
    [void]$out.Add("文件数 $($rows.Count)，命中总数 $total，有命中文件数 $($bad.Count)，exit!=0 文件数 $(@($rows | Where-Object { $_.Exit -ne 0 }).Count)。")
    [void]$out.Add("")
    [void]$out.Add("## 按检查项分布")
    [void]$out.Add("")
    [void]$out.Add("| 检查项 | 条数 |")
    [void]$out.Add("|---|---|")
    foreach ($k in ($checks.Keys | Sort-Object { -$checks[$_] })) { [void]$out.Add("| $k | $($checks[$k]) |") }
    $out | Set-Content -Encoding utf8 build/tidy-baseline.txt
    ""
    "done total=$total files=$($files.Count) elapsed=$elapsed"
    foreach ($k in ($checks.Keys | Sort-Object { -$checks[$_] })) { "$k=$($checks[$k])" }
    exit 0
}

Write-Host "用法：scripts/tidy.ps1 -File <file.cpp> | -Full"
exit 2
