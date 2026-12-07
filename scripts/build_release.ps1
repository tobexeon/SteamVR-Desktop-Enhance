# 一键构建脚本：编译全部二进制 -> 生成安装程序 -> 生成源码包与 SHA256
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot  = Split-Path -Parent $scriptDir

# 版本号以 src\version.h 为唯一来源，避免打包文件名与二进制实际版本漂移
$versionHeader = Join-Path $repoRoot 'src\version.h'
$Version = $null
if (Test-Path -LiteralPath $versionHeader) {
    $m = Select-String -LiteralPath $versionHeader -Pattern 'kProductVersionA\[\]\s*=\s*"([^"]+)"' -List
    if ($m) { $Version = $m.Matches[0].Groups[1].Value }
}
if ([string]::IsNullOrWhiteSpace($Version)) {
    throw "无法从 src\version.h 解析版本号：$versionHeader"
}

Write-Host "========================================================" -ForegroundColor Cyan
Write-Host "  SteamVR Desktop Enhance $Version" -ForegroundColor Cyan
Write-Host "========================================================" -ForegroundColor Cyan

# 1. 编译 C++ / ASM 二进制
$buildCmd = Join-Path $repoRoot 'src\build.cmd'
if (-not (Test-Path -LiteralPath $buildCmd)) { throw "找不到编译脚本：$buildCmd" }

Write-Host '[1/4] 编译二进制...' -ForegroundColor Cyan
& cmd.exe /c "`"$buildCmd`""
if ($LASTEXITCODE -ne 0) { throw "src\build.cmd 编译失败（退出码 $LASTEXITCODE）。" }

# 2. 生成安装程序
Write-Host '[2/4] 生成安装程序...' -ForegroundColor Cyan
$iscc = @(
    'C:\Program Files\Inno Setup 7\iscc.exe',
    'C:\Program Files (x86)\Inno Setup 7\iscc.exe',
    'C:\Program Files\Inno Setup 6\iscc.exe',
    'C:\Program Files (x86)\Inno Setup 6\iscc.exe'
) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1

if (-not $iscc) { throw '未找到 iscc.exe，请先安装 Inno Setup 6/7。' }

$iss = Join-Path $repoRoot 'installer\sde.iss'
& $iscc "/DMyVersion=$Version" $iss | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Inno Setup 编译失败（退出码 $LASTEXITCODE）。" }

$setupPath = Join-Path $repoRoot "dist\SteamVR-Desktop-Enhance-Setup-$Version.exe"
if (-not (Test-Path -LiteralPath $setupPath)) { throw "未生成安装程序：$setupPath" }

# 3. 生成源码包（供自行编译/审计）
Write-Host '[3/4] 生成源码包...' -ForegroundColor Cyan
$stageName = "SteamVR-Desktop-Enhance-$Version-src"
$stageDir  = Join-Path $env:TEMP $stageName
if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force }
New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

foreach ($d in @('src', 'scripts', 'installer', 'files')) {
    $src = Join-Path $repoRoot $d
    if (Test-Path -LiteralPath $src) {
        Copy-Item -LiteralPath $src -Destination $stageDir -Recurse -Force
    }
}
foreach ($f in @('README.md', 'README.zh-CN.md', 'CHANGELOG.md', 'LICENSE')) {
    $p = Join-Path $repoRoot $f
    if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination $stageDir -Force }
}
Get-ChildItem -LiteralPath $stageDir -Recurse -Include '*.obj', '*.lib', '*.exp', '*.res', '*.pdb' |
    Remove-Item -Force -ErrorAction SilentlyContinue

$zipPath = Join-Path $repoRoot "dist\$stageName.zip"
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stageDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $true)
Remove-Item -LiteralPath $stageDir -Recurse -Force

# 4. 输出校验信息
Write-Host '[4/4] 生成完成：' -ForegroundColor Green
foreach ($p in @($setupPath, $zipPath)) {
    $item = Get-Item -LiteralPath $p
    $hash = (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host ("  {0}" -f $item.Name)
    Write-Host ("    大小   : {0:N0} bytes ({1:N2} MB)" -f $item.Length, ($item.Length / 1MB))
    Write-Host ("    SHA256 : {0}" -f $hash)
}
