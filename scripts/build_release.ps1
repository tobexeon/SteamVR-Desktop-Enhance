# 一键打包脚本：编译全部产物并生成 dist\SteamVR-Desktop-HDR-Fix-v1.1.0.zip 及 SHA256
$ErrorActionPreference = 'Stop'

$Version = '1.1.0'
$PackageName = "SteamVR-Desktop-HDR-Fix-v$Version"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot  = Split-Path -Parent $scriptDir

Write-Host "========================================================" -ForegroundColor Cyan
Write-Host "  Building $PackageName" -ForegroundColor Cyan
Write-Host "========================================================" -ForegroundColor Cyan

# 1. 编译 C++ / ASM 二进制
$buildCmd = Join-Path $repoRoot 'src\build.cmd'
if (-not (Test-Path -LiteralPath $buildCmd)) {
    throw "找不到编译脚本：$buildCmd"
}

Write-Host '[1/4] 正在调用 src\build.cmd 编译全部二进制...' -ForegroundColor Cyan
& cmd.exe /c "`"$buildCmd`""
if ($LASTEXITCODE -ne 0) {
    throw "src\build.cmd 编译失败（退出码 $LASTEXITCODE）。"
}

$requiredFiles = @(
    'files\dxgi.dll',
    'files\vrdashboard_input_helper.exe',
    'files\steamvr_hdr_fix_diag.exe',
    'files\steamvr_hdr_fix.ini',
    'README.md',
    'LICENSE',
    'CHANGELOG.md',
    '一键安装SteamVR桌面HDR修复.cmd',
    '一键卸载SteamVR桌面HDR修复.cmd'
)
foreach ($rel in $requiredFiles) {
    $full = Join-Path $repoRoot $rel
    if (-not (Test-Path -LiteralPath $full)) {
        throw "缺少发布必需文件：$full"
    }
}

# 2. 清理并组装 dist 目录
Write-Host '[2/4] 正在组装发布目录...' -ForegroundColor Cyan
$distRoot = Join-Path $repoRoot 'dist'
if (Test-Path -LiteralPath $distRoot) {
    Remove-Item -LiteralPath $distRoot -Recurse -Force
}

$stageDir = Join-Path $distRoot $PackageName
$stageFiles   = Join-Path $stageDir 'files'
$stageScripts = Join-Path $stageDir 'scripts'
$stageSrc     = Join-Path $stageDir 'src'

New-Item -ItemType Directory -Path $stageFiles, $stageScripts, $stageSrc -Force | Out-Null

foreach ($top in @('README.md', 'LICENSE', 'CHANGELOG.md', '一键安装SteamVR桌面HDR修复.cmd', '一键卸载SteamVR桌面HDR修复.cmd')) {
    Copy-Item -LiteralPath (Join-Path $repoRoot $top) -Destination $stageDir -Force
}

foreach ($f in @('dxgi.dll', 'vrdashboard_input_helper.exe', 'steamvr_hdr_fix_diag.exe', 'steamvr_hdr_fix.ini')) {
    Copy-Item -LiteralPath (Join-Path $repoRoot "files\$f") -Destination $stageFiles -Force
}

Get-ChildItem -LiteralPath (Join-Path $repoRoot 'scripts') -Filter '*.ps1' -File | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination $stageScripts -Force
}

$srcAllowedExts = @('.cpp', '.h', '.asm', '.def', '.manifest', '.rc', '.cmd')
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'src') -File | ForEach-Object {
    if ($srcAllowedExts -contains $_.Extension.ToLowerInvariant()) {
        Copy-Item -LiteralPath $_.FullName -Destination $stageSrc -Force
    }
}

# 3. 压缩打包 zip
Write-Host '[3/4] 正在生成 Zip 发布包...' -ForegroundColor Cyan
$zipPath = Join-Path $distRoot "$PackageName.zip"
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stageDir,
    $zipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $true
)

# 4. 输出校验信息
Write-Host '[4/4] 生成完成：' -ForegroundColor Green
$zipItem = Get-Item -LiteralPath $zipPath
$hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("  包路径 : {0}" -f $zipPath)
Write-Host ("  大小   : {0:N0} bytes ({1:N2} KB)" -f $zipItem.Length, ($zipItem.Length / 1KB))
Write-Host ("  SHA256 : {0}" -f $hash)
