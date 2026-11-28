# SteamVR 桌面视图 HDR 颜色修复 - 一键卸载脚本
# 移除代理 dxgi.dll 和 steamvr_hdr_fix.ini，完全恢复原始状态

$ErrorActionPreference = 'Stop'

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-SteamVRBinDir {
    $candidates = New-Object System.Collections.Generic.List[string]

    $steamPaths = @()
    foreach ($regPath in @('HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'HKLM:\SOFTWARE\Valve\Steam')) {
        try {
            $props = Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue
            if ($props.SteamPath) { $steamPaths += ($props.SteamPath -replace '/', '\') }
            if ($props.InstallPath) { $steamPaths += ($props.InstallPath -replace '/', '\') }
        } catch {}
    }

    foreach ($sp in ($steamPaths | Select-Object -Unique)) {
        $d = Join-Path $sp 'steamapps\common\SteamVR\bin\win64'
        if (-not $candidates.Contains($d)) { $candidates.Add($d) }

        $vdf = Join-Path $sp 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            try {
                $content = Get-Content -LiteralPath $vdf -Raw -ErrorAction SilentlyContinue
                $matches = [regex]::Matches($content, '"path"\s+"([^"]+)"')
                foreach ($m in $matches) {
                    $lib = $m.Groups[1].Value -replace '\\\\', '\'
                    $d2 = Join-Path $lib 'steamapps\common\SteamVR\bin\win64'
                    if (-not $candidates.Contains($d2)) { $candidates.Add($d2) }
                }
            } catch {}
        }
    }

    foreach ($drive in @('C', 'D', 'E', 'F', 'G')) {
        foreach ($sub in @(
            "${drive}:\Program Files (x86)\Steam\steamapps\common\SteamVR\bin\win64",
            "${drive}:\Steam\steamapps\common\SteamVR\bin\win64",
            "${drive}:\SteamLibrary\steamapps\common\SteamVR\bin\win64"
        )) {
            if (-not $candidates.Contains($sub)) { $candidates.Add($sub) }
        }
    }

    $valid = @()
    foreach ($dir in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $dir 'vrdashboard.exe')) -and -not ($valid -contains $dir)) {
            $valid += $dir
        }
    }

    if ($valid.Count -eq 1) { return $valid[0] }
    if ($valid.Count -gt 1) {
        Write-Host '检测到多个 SteamVR 安装目录：' -ForegroundColor Yellow
        for ($i = 0; $i -lt $valid.Count; $i++) {
            Write-Host ("  [{0}] {1}" -f ($i + 1), $valid[$i])
        }
        $choice = Read-Host '请输入要卸载的序号（直接回车默认选 1）'
        if ([string]::IsNullOrWhiteSpace($choice)) { return $valid[0] }
        $idx = 0
        if ([int]::TryParse($choice, [ref]$idx) -and $idx -ge 1 -and $idx -le $valid.Count) {
            return $valid[$idx - 1]
        }
        return $valid[0]
    }

    Write-Host '[提示] 未能自动定位 SteamVR 安装目录。' -ForegroundColor Yellow
    $manual = (Read-Host '请手动输入 SteamVR 目录路径').Trim().Trim('"')
    if ($manual) {
        if (Test-Path -LiteralPath (Join-Path $manual 'vrdashboard.exe')) { return $manual }
        $sub = Join-Path $manual 'bin\win64'
        if (Test-Path -LiteralPath (Join-Path $sub 'vrdashboard.exe')) { return $sub }
    }
    throw "未在指定路径找到 SteamVR 的 vrdashboard.exe：$manual"
}

Write-Host '========================================================' -ForegroundColor Cyan
Write-Host '  SteamVR 桌面视图 HDR 颜色修复 - 一键卸载' -ForegroundColor Cyan
Write-Host '========================================================' -ForegroundColor Cyan
Write-Host ''

if (-not (Test-IsAdmin)) {
    Write-Host '[错误] 请以管理员身份运行本脚本（直接双击“一键卸载SteamVR桌面HDR修复.cmd”即可自动提权）。' -ForegroundColor Red
    Read-Host '按回车键退出'
    exit 1
}

try {
    $binDir = Find-SteamVRBinDir
    Write-Host "[1/3] 已定位 SteamVR 目录：$binDir" -ForegroundColor Green

    Write-Host '[2/3] 关闭 SteamVR 桌面进程以便解锁文件...' -ForegroundColor Cyan
    Get-Process -Name 'vrdashboard' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2

    Write-Host '[3/3] 正在移除补丁文件...' -ForegroundColor Cyan
    $dstDll = Join-Path $binDir 'dxgi.dll'
    $bakDll = Join-Path $binDir 'dxgi.dll.orig.bak'
    $dstIni = Join-Path $binDir 'steamvr_hdr_fix.ini'

    if (Test-Path -LiteralPath $dstDll) {
        Remove-Item -LiteralPath $dstDll -Force
        Write-Host "  - 已删除：$dstDll"
    } else {
        Write-Host '  - 未发现 dxgi.dll，无需删除。'
    }

    if (Test-Path -LiteralPath $bakDll) {
        Move-Item -LiteralPath $bakDll -Destination $dstDll -Force
        Write-Host "  - 已恢复原本备份的第三方 dxgi.dll：$dstDll" -ForegroundColor Yellow
    }

    if (Test-Path -LiteralPath $dstIni) {
        Remove-Item -LiteralPath $dstIni -Force
        Write-Host "  - 已删除：$dstIni"
    }

    Write-Host ''
    Write-Host '========================================================' -ForegroundColor Green
    Write-Host '  卸载完成！SteamVR 已恢复原始状态。' -ForegroundColor Green
    Write-Host '========================================================' -ForegroundColor Green
    Write-Host '请重新启动 SteamVR 即可。' -ForegroundColor Yellow
    Write-Host ''
} catch {
    Write-Host ''
    Write-Host "[错误] 卸载失败：$($_.Exception.Message)" -ForegroundColor Red
    Write-Host ''
    Read-Host '按回车键退出'
    exit 1
}

Read-Host '按回车键退出'
