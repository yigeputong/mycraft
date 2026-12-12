# ============================================================
# Mycraft 发布打包脚本
# 用法（在项目根或任意目录）：
#   .\scripts\package.ps1
#   .\scripts\package.ps1 -Configuration Release -BuildDir build-release
# 输出：dist\mycraft-v<版本>-win64.zip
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
    Write-Error "无法从 CMakeLists.txt 解析版本号"
}
$Version = $Matches[1]
$Name = "mycraft-v$Version-win64"
$SourceDir = Join-Path $ProjectRoot "$BuildDir\$Configuration"
$DistDir = Join-Path $ProjectRoot "dist"
$StageDir = Join-Path $DistDir $Name
$ZipPath = Join-Path $DistDir "$Name.zip"

# ---- 前置检查：只打包新客户端 ----
$ClientExe = Join-Path $SourceDir "mycraft.exe"
if (-not (Test-Path $ClientExe)) {
    Write-Error "找不到 $ClientExe，先跑：cmake --build $BuildDir --config $Configuration --target mycraft"
}
if (-not (Test-Path (Join-Path $SourceDir "assets\data"))) {
    Write-Error "找不到 $SourceDir\assets\data，先构建 copy_assets（现在挂在 mycraft 的 POST_BUILD 上）"
}

# ---- 清理旧 staging ----
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
if (-not (Test-Path $DistDir)) { New-Item -ItemType Directory -Path $DistDir | Out-Null }
New-Item -ItemType Directory -Path $StageDir | Out-Null

# ---- 拷可执行文件（客户端 + 专用服务端） ----
Copy-Item $ClientExe $StageDir
$ServerExe = Join-Path $SourceDir "mycraft-server.exe"
if (Test-Path $ServerExe) {
    Copy-Item $ServerExe $StageDir
} else {
    Write-Warning "没找到 mycraft-server.exe（只打包客户端）：先构建 --target mycraft-server"
}

# ---- 拷所有运行期 DLL ----
Get-ChildItem (Join-Path $SourceDir "*.dll") -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item $_.FullName $StageDir
}

# ---- 拷 assets（数据/语言/贴图/生成的着色器） ----
Copy-Item -Recurse (Join-Path $SourceDir "assets") $StageDir

# ---- 附带文档 ----
Copy-Item (Join-Path $ProjectRoot "CHANGELOG.md") $StageDir
Copy-Item (Join-Path $ProjectRoot "README.md") $StageDir

# ---- 打 zip ----
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal

# ---- 结果 ----
$sizeMB = [math]::Round((Get-Item $ZipPath).Length / 1MB, 2)
Write-Host ""
Write-Host "打包完成：" -ForegroundColor Green
Write-Host "  $ZipPath ($sizeMB MB)"
