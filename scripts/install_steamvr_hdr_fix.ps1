# SteamVR 桌面视图 HDR 颜色修复 - 一键安装脚本
# 仅部署透明代理 dxgi.dll（不修改 SteamVR 任何原版文件）及配置文件 steamvr_hdr_fix.ini

$ErrorActionPreference = 'Stop'

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-SteamVRBinDir {
    $candidates = New-Object System.Collections.Generic.List[string]

    # 1. 从注册表读取 Steam 路径并解析 libraryfolders.vdf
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

    # 2. 检查常见盘符路径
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

    if ($valid.Count -eq 1) {
        return $valid[0]
    } elseif ($valid.Count -gt 1) {
        Write-Host '检测到多个 SteamVR 安装目录：' -ForegroundColor Yellow
        for ($i = 0; $i -lt $valid.Count; $i++) {
            Write-Host ("  [{0}] {1}" -f ($i + 1), $valid[$i])
        }
        $choice = Read-Host '请输入要安装的序号（直接回车默认选 1）'
        if ([string]::IsNullOrWhiteSpace($choice)) { return $valid[0] }
        $idx = 0
        if ([int]::TryParse($choice, [ref]$idx) -and $idx -ge 1 -and $idx -le $valid.Count) {
            return $valid[$idx - 1]
        }
        return $valid[0]
    }

    Write-Host '[提示] 未能自动定位 SteamVR 安装目录。' -ForegroundColor Yellow
    Write-Host '请输入 SteamVR 目录路径（例如 D:\SteamLibrary\steamapps\common\SteamVR，可直接拖入文件夹）：'
    $manual = (Read-Host 'SteamVR 目录').Trim().Trim('"')
    if ($manual) {
        if (Test-Path -LiteralPath (Join-Path $manual 'vrdashboard.exe')) { return $manual }
        $sub = Join-Path $manual 'bin\win64'
        if (Test-Path -LiteralPath (Join-Path $sub 'vrdashboard.exe')) { return $sub }
    }
    throw "未在指定路径找到 SteamVR 的 vrdashboard.exe：$manual"
}

Write-Host '========================================================' -ForegroundColor Cyan
Write-Host '  SteamVR 桌面视图 HDR 颜色修复 - 一键安装' -ForegroundColor Cyan
Write-Host '========================================================' -ForegroundColor Cyan
Write-Host ''

if (-not (Test-IsAdmin)) {
    Write-Host '[错误] 请以管理员身份运行本脚本（直接双击“一键安装SteamVR桌面HDR修复.cmd”即可自动提权）。' -ForegroundColor Red
    Read-Host '按回车键退出'
    exit 1
}

try {
    $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
    $moduleRoot = Split-Path -Parent $scriptDir
    $srcDll = Join-Path $moduleRoot 'files\dxgi.dll'

    if (-not (Test-Path -LiteralPath $srcDll)) {
        throw "找不到核心文件：$srcDll`n请确认已完整解压压缩包，或先运行 src\build.cmd 编译生成 dxgi.dll。"
    }

    $binDir = Find-SteamVRBinDir
    Write-Host "[1/4] 已定位 SteamVR 目录：$binDir" -ForegroundColor Green

    Write-Host '[2/4] 检查 SteamVR 桌面进程状态...' -ForegroundColor Cyan
    $running = @(Get-Process -Name 'vrdashboard','vrmonitor','vrserver','vrcompositor' -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        Write-Host '  - 检测到 SteamVR 正在运行，正在关闭 vrdashboard 以便更新文件...' -ForegroundColor Yellow
        Get-Process -Name 'vrdashboard' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 2
    }

    Write-Host '[3/4] 正在部署透明代理 dxgi.dll...' -ForegroundColor Cyan
    $dstDll = Join-Path $binDir 'dxgi.dll'
    $bakDll = Join-Path $binDir 'dxgi.dll.orig.bak'

    if ((Test-Path -LiteralPath $dstDll) -and -not (Test-Path -LiteralPath $bakDll)) {
        $rawBytes = [System.IO.File]::ReadAllBytes($dstDll)
        $utf16Sig = [System.Text.Encoding]::Unicode.GetBytes('STEAMVR_HDR_PROXY_FORCE')
        $isOurProxy = $false
        for ($i = 0; $i -le ($rawBytes.Length - $utf16Sig.Length); $i++) {
            $match = $true
            for ($j = 0; $j -lt $utf16Sig.Length; $j++) {
                if ($rawBytes[$i + $j] -ne $utf16Sig[$j]) { $match = $false; break }
            }
            if ($match) { $isOurProxy = $true; break }
        }
        if (-not $isOurProxy) {
            Copy-Item -LiteralPath $dstDll -Destination $bakDll -Force
            Write-Host "  - 检测到目录中已有第三方 dxgi.dll，已自动备份至：$bakDll" -ForegroundColor Yellow
        }
    }

    Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
    Write-Host "  - 已写入：$dstDll"

    Write-Host '[4/4] 正在检查配置文件 steamvr_hdr_fix.ini...' -ForegroundColor Cyan
    $dstIni = Join-Path $binDir 'steamvr_hdr_fix.ini'
    if (Test-Path -LiteralPath $dstIni) {
        Write-Host "  - 检测到已存在配置文件，保留你原有的自定义设置：$dstIni" -ForegroundColor Yellow
    } else {
        $defaultIni = @"
; SteamVR 桌面视图 HDR 修复配置文件（支持修改保存后 2 秒内实时热重载，无需重启 SteamVR！）
;
; 参数说明：
; - tone_map_mode:
;     0 = BT.2390 平衡模式（推荐默认：兼顾桌面清晰白底与 HDR 视频电影高光层次）
;     1 = BT.2390 电影/视频模式（高光层次最丰富，适合在 SteamVR 桌面看 HDR 视频）
;     2 = 经典桌面模式（纯保护 SDR 白底）
; - contrast:        对比度微调，默认 1.0（范围 0.8~1.3）
; - saturation:      饱和度微调，默认 1.0（范围 0.5~1.5）
; - highlight_desat: 极高光自然去饱和强度，默认 0.35（范围 0.0~1.0）
; - enable_icc:      0=关闭（默认，通用标准映射）；1=启用自定义 Windows HDR Calibration .icc (MHC2) 校色文件
; - icc_strength:    ICC 色彩矩阵强度，默认 0.6（范围 0.0~2.0）
; - icc_path:        .icc 文件路径（支持相对路径或完整路径；本文件采用 UTF-16 LE 编码支持中文路径）

[HDR]
tone_map_mode=0
contrast=1.0
saturation=1.0
highlight_desat=0.35
enable_icc=0
icc_strength=0.6
icc_path=
"@
        Set-Content -LiteralPath $dstIni -Value $defaultIni -Encoding Unicode
        Write-Host "  - 已创建默认配置（UTF-16 LE）：$dstIni"
    }

    Write-Host ''
    Write-Host '========================================================' -ForegroundColor Green
    Write-Host '  安装完成！' -ForegroundColor Green
    Write-Host '========================================================' -ForegroundColor Green
    Write-Host '下一步操作：' -ForegroundColor Yellow
    Write-Host '  1. 重新启动 SteamVR，打开 SteamVR 菜单中的“桌面”视图即可看到修复后的 HDR 色彩。'
    Write-Host '  2. 运行日志位于：%TEMP%\steamvr_hdr_fix.log'
    Write-Host '  3. 如需切换电影/平衡模式或套用个人 HDR .icc 校色文件，编辑以下文件保存后 2 秒内实时生效：'
    Write-Host "     $dstIni"
    Write-Host ''
} catch {
    Write-Host ''
    Write-Host "[错误] 安装失败：$($_.Exception.Message)" -ForegroundColor Red
    Write-Host ''
    Read-Host '按回车键退出'
    exit 1
}

Read-Host '按回车键退出'
