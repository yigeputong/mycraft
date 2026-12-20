# ============================================================
# Mycraft 发布打包脚本
# 用法（在项目根或任意目录）：
#   .\scripts\package.ps1
#   .\scripts\package.ps1 -Configuration RelWithDebInfo -BuildDir build\clang
# 输出：dist\mycraft-v<版本>-win64.zip
# 契约：压缩包根目录只有 assets/、MyCraft.dll、MyCraftGame.exe、MyCraftGameServer.exe。
# ============================================================
param(
    [string]$Configuration = "Release",
    [string]$BuildDir = "build\clang"
)
$ErrorActionPreference = "Stop"

$ProjectRoot = Resolve-Path "$PSScriptRoot\.."

# ---- 版本从根 CMakeLists 读，避免和代码漂移 ----
$cmakeText = Get-Content -LiteralPath "$ProjectRoot\CMakeLists.txt" -Raw
if ($cmakeText -notmatch 'project\(mycraft VERSION ([0-9]+\.[0-9]+\.[0-9]+)') {
    throw "无法从 CMakeLists.txt 解析版本号"
}
$Version = $Matches[1]
$Name = "mycraft-v$Version-win64"
$SourceDir = Join-Path $ProjectRoot "$BuildDir\$Configuration"
$DistDir = Join-Path $ProjectRoot "dist"
$StageDir = Join-Path $DistDir $Name
$ZipPath = Join-Path $DistDir "$Name.zip"

# ---- 发布白名单：缺失即失败，绝不通配整个构建目录 ----
$RuntimeFiles = @("MyCraft.dll", "MyCraftGame.exe", "MyCraftGameServer.exe")
foreach ($fileName in $RuntimeFiles) {
    $sourceFile = Join-Path $SourceDir $fileName
    if (-not (Test-Path -LiteralPath $sourceFile -PathType Leaf)) {
        throw "找不到 $sourceFile；先构建同一配置下的 MyCraft、mycraft、mycraft-server"
    }
}
$SourceAssets = Join-Path $SourceDir "assets"
if (-not (Test-Path -LiteralPath $SourceAssets -PathType Container)) {
    throw "找不到 $SourceAssets；先构建客户端/服务端以生成运行期资产"
}
if (-not (Test-Path -LiteralPath (Join-Path $SourceAssets "data") -PathType Container)) {
    throw "运行期资产不完整：缺少 $SourceAssets\data"
}

# ---- 清理旧 staging 与旧包，只从白名单重建 ----
if (Test-Path -LiteralPath $StageDir) { Remove-Item -Recurse -Force -LiteralPath $StageDir }
if (-not (Test-Path -LiteralPath $DistDir)) { New-Item -ItemType Directory -Path $DistDir | Out-Null }
if (Test-Path -LiteralPath $ZipPath) { Remove-Item -Force -LiteralPath $ZipPath }
New-Item -ItemType Directory -Path $StageDir | Out-Null

foreach ($fileName in $RuntimeFiles) {
    Copy-Item -LiteralPath (Join-Path $SourceDir $fileName) -Destination (Join-Path $StageDir $fileName)
}
Copy-Item -LiteralPath $SourceAssets -Destination (Join-Path $StageDir "assets") -Recurse

# ---- staging 顶层必须严格等于四项，排除旧产物、文档和调试文件 ----
$ExpectedTop = @($RuntimeFiles + "assets" | Sort-Object)
$StagedTop = @(Get-ChildItem -LiteralPath $StageDir -Force | ForEach-Object { $_.Name } | Sort-Object)
if (Compare-Object -ReferenceObject $ExpectedTop -DifferenceObject $StagedTop) {
    throw "staging 顶层不符合发布契约：$($StagedTop -join ', ')"
}

# ---- 压缩包根就是这四项（不额外套版本目录）；assets 下保留目录结构 ----
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal

# ---- 回读 zip 验证，不只相信 staging ----
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
try {
    $entries = @($archive.Entries | ForEach-Object { $_.FullName.Replace("\", "/") })
    $topNames = @($entries | ForEach-Object { ($_ -split '/', 2)[0] } | Sort-Object -Unique)
    if (Compare-Object -ReferenceObject $ExpectedTop -DifferenceObject $topNames) {
        throw "zip 顶层不符合发布契约：$($topNames -join ', ')"
    }
    foreach ($entry in $entries) {
        if (($entry -notin $RuntimeFiles) -and (-not $entry.StartsWith("assets/"))) {
            throw "zip 含有白名单之外的文件：$entry"
        }
    }
    foreach ($fileName in $RuntimeFiles) {
        if ($entries -notcontains $fileName) { throw "zip 缺少 $fileName" }
    }
} finally {
    $archive.Dispose()
}

$sizeMB = [math]::Round((Get-Item -LiteralPath $ZipPath).Length / 1MB, 2)
Write-Host ""
Write-Host "打包完成：" -ForegroundColor Green
Write-Host "  $ZipPath ($sizeMB MB)"
