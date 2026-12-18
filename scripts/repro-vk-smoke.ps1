<#
.SYNOPSIS
循环运行 mc-smoke --vulkan --headless，遇非零退出（含超时）即停，逐轮日志留在 -OutDir。
.DESCRIPTION
默认在 build\clang\RelWithDebInfo 找 mc-smoke.exe。每轮输出 run-NNN.log，首行是
"run NNN | exit=... | elapsed=...s | args=..."。再次运行时，上一次的 run-*.log 与 summary.txt
会先移到 <OutDir>\history\<时间戳>\，不丢旧证据。
#>
#requires -Version 7
[CmdletBinding()]
param(
    [int]$Runs = 200,
    [int]$TimeoutSec = 60,
    [string]$OutDir = "build\vk-crash",
    [switch]$RhiDebug
)
Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not [System.IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
$OutDir = [System.IO.Path]::GetFullPath($OutDir)
$exe = Join-Path $repoRoot "build\clang\RelWithDebInfo\mc-smoke.exe"
if (-not (Test-Path -LiteralPath $exe)) { throw "找不到 $exe，请先构建 build\clang（RelWithDebInfo）" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# 重复执行不覆盖旧证据：把上一批本轮命名的日志挪进 history。
$old = @(Get-ChildItem -LiteralPath $OutDir -File | Where-Object { $_.Name -match "^run-\d+\.log$" -or $_.Name -eq "summary.txt" })
if ($old.Count -gt 0) {
    $histDir = Join-Path $OutDir ("history\" + (Get-Date -Format "yyyyMMdd-HHmmss"))
    New-Item -ItemType Directory -Force -Path $histDir | Out-Null
    foreach ($f in $old) { Move-Item -LiteralPath $f.FullName -Destination (Join-Path $histDir $f.Name) -Force }
}

# --rhi-debug 需要 loader 能找到校验层。脚本进程内临时设置 VK_LAYER_PATH，不改系统环境、
# 不写进产品代码；结束（含异常）后还原。
$savedLayerPath = $env:VK_LAYER_PATH
$layerDir = $null
if ($RhiDebug) {
    if ($env:VK_LAYER_PATH -and (Test-Path -LiteralPath (Join-Path $env:VK_LAYER_PATH "VkLayer_khronos_validation.json"))) {
        $layerDir = $env:VK_LAYER_PATH
    }
    if (-not $layerDir -and $env:VULKAN_SDK -and (Test-Path -LiteralPath (Join-Path $env:VULKAN_SDK "Bin\VkLayer_khronos_validation.json"))) {
        $layerDir = Join-Path $env:VULKAN_SDK "Bin"
    }
    if (-not $layerDir -and (Test-Path -LiteralPath "C:\VulkanSDK")) {
        $cand = Get-ChildItem -LiteralPath "C:\VulkanSDK" -Directory | Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName "Bin" } | Where-Object { Test-Path -LiteralPath (Join-Path $_ "VkLayer_khronos_validation.json") } | Select-Object -First 1
        if ($cand) { $layerDir = $cand }
    }
    if ($layerDir) { $env:VK_LAYER_PATH = $layerDir; Write-Host "VK_LAYER_PATH=$layerDir" }
    else { Write-Warning "找不到 VkLayer_khronos_validation.json；--rhi-debug 会在日志里报层缺失并降级" }
}

$argsList = @("--vulkan", "--headless")
if ($RhiDebug) { $argsList += "--rhi-debug" }
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$failedRun = 0; $failedExit = $null; $timedOut = $false
$results = [System.Collections.Generic.List[string]]::new()
$process = $null
try {
    for ($i = 1; $i -le $Runs; $i++) {
        $tag = "{0:D3}" -f $i
        $logPath = Join-Path $OutDir ("run-$tag.log")
        $outPath = Join-Path $OutDir ("run-$tag.stdout.tmp")
        $errPath = Join-Path $OutDir ("run-$tag.stderr.tmp")
        $round = [System.Diagnostics.Stopwatch]::StartNew()
        $timedOut = $false
        $process = Start-Process -FilePath $exe -ArgumentList $argsList -PassThru -WindowStyle Hidden -RedirectStandardOutput $outPath -RedirectStandardError $errPath
        if (-not $process.WaitForExit($TimeoutSec * 1000)) {
            $timedOut = $true
            try { $process.Kill($true) } catch { }
            $null = $process.WaitForExit(10000)
        }
        $round.Stop()
        $process.Refresh()
        $nativeExit = if ($timedOut) { "TIMEOUT" } else { $process.ExitCode }
        $hexExit = if ($timedOut) { "-" } else { "0x{0:X8}" -f ($process.ExitCode -band 0xFFFFFFFFL) }
        $ok = (-not $timedOut) -and ($process.ExitCode -eq 0)
        $firstLine = "run $tag | exit=$nativeExit ($hexExit) | elapsed=$([Math]::Round($round.Elapsed.TotalSeconds, 2))s | args=$($argsList -join " ") | first=$($i -eq 1)"
        $stdout = if (Test-Path -LiteralPath $outPath) { Get-Content -LiteralPath $outPath -Raw -ErrorAction SilentlyContinue } else { "" }
        $stderr = if (Test-Path -LiteralPath $errPath) { Get-Content -LiteralPath $errPath -Raw -ErrorAction SilentlyContinue } else { "" }
        $body = [System.Text.StringBuilder]::new()
        [void]$body.AppendLine($firstLine)
        if ($stdout) { [void]$body.Append($stdout); if (-not $stdout.EndsWith("$([char]10)")) { [void]$body.AppendLine() } }
        if ($stderr) { [void]$body.Append("[stderr]$([char]10)"); [void]$body.Append($stderr); if (-not $stderr.EndsWith("$([char]10)")) { [void]$body.AppendLine() } }
        [System.IO.File]::WriteAllText($logPath, $body.ToString(), [System.Text.UTF8Encoding]::new($false))
        Remove-Item -LiteralPath $outPath, $errPath -Force -ErrorAction SilentlyContinue
        $line = "run $tag exit=$nativeExit elapsed=$([Math]::Round($round.Elapsed.TotalSeconds, 2))s ok=$ok"
        $results.Add($line)
        Write-Host $line
        if (-not $ok) { $failedRun = $i; $failedExit = "$nativeExit ($hexExit)"; break }
    }
} finally {
    if ($process -and -not $process.HasExited) { try { $process.Kill($true) } catch { }; try { $null = $process.WaitForExit(5000) } catch { } }
    if ($RhiDebug -and $null -ne $layerDir) {
        if ($null -eq $savedLayerPath) { Remove-Item Env:VK_LAYER_PATH -ErrorAction SilentlyContinue } else { $env:VK_LAYER_PATH = $savedLayerPath }
    }
}
$sw.Stop()
$total = $results.Count
$summary = @(
    "runs_total=$total requested=$Runs rhi_debug=$([bool]$RhiDebug) failed_run=$failedRun failed_exit=$failedExit timed_out=$timedOut elapsed_total=$([Math]::Round($sw.Elapsed.TotalSeconds, 1))s out_dir=$OutDir",
    "exe=$exe",
    "started=$(Get-Date -Format o)"
) + $results
[System.IO.File]::WriteAllLines((Join-Path $OutDir "summary.txt"), $summary, [System.Text.UTF8Encoding]::new($false))
Write-Host ""
Write-Host ("total={0}/{1} failed_run={2} failed_exit={3} elapsed={4}s out={5}" -f $total, $Runs, $failedRun, $failedExit, [Math]::Round($sw.Elapsed.TotalSeconds, 1), $OutDir)
if ($failedRun -gt 0) { exit 2 } else { exit 0 }
