# SteamVR 桌面视图 HDR 颜色修复 - 一键卸载脚本
# 移除代理 dxgi.dll、steamvr_hdr_fix.ini、管理员输入辅助进程、诊断工具及其计划任务/注册表项

$ErrorActionPreference = 'Stop'

$HelperTaskName = 'SteamVRHdrFixInputHelper'
$HelperRegKey   = 'HKLM:\SOFTWARE\SteamVRHdrFix'

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

# 纯字符串拼接路径，不经过 PowerShell 提供程序（避免 Join-Path 对不存在的盘符抛终止错误）
function Join-ChildPath {
    param([string]$Base, [string]$Child)
    if ([string]::IsNullOrWhiteSpace($Base)) { return '' }
    return ($Base.TrimEnd('\') + '\' + $Child.TrimStart('\'))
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
        $d = Join-ChildPath $sp 'steamapps\common\SteamVR\bin\win64'
        if (-not $candidates.Contains($d)) { $candidates.Add($d) }

        $vdf = Join-ChildPath $sp 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            try {
                $content = Get-Content -LiteralPath $vdf -Raw -ErrorAction SilentlyContinue
                $matches = [regex]::Matches($content, '"path"\s+"([^"]+)"')
                foreach ($m in $matches) {
                    $lib = $m.Groups[1].Value -replace '\\\\', '\'
                    $d2 = Join-ChildPath $lib 'steamapps\common\SteamVR\bin\win64'
                    if (-not $candidates.Contains($d2)) { $candidates.Add($d2) }
                }
            } catch {}
        }
    }

    foreach ($drive in @('C', 'D', 'E', 'F', 'G')) {
        # 只探测真实存在的盘符
        if (-not (Test-Path -LiteralPath "${drive}:\")) { continue }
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
        if ((Test-Path -LiteralPath (Join-ChildPath $dir 'vrdashboard.exe')) -and -not ($valid -contains $dir)) {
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
        if (Test-Path -LiteralPath (Join-ChildPath $manual 'vrdashboard.exe')) { return $manual }
        $sub = Join-ChildPath $manual 'bin\win64'
        if (Test-Path -LiteralPath (Join-ChildPath $sub 'vrdashboard.exe')) { return $sub }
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
    # 先无条件清理提权组件：即使 SteamVR 已被卸载/移动，也不能把计划任务和
    # 高完整性进程留在系统里。
    Write-Host '[1/4] 关闭并移除输入辅助进程与诊断工具...' -ForegroundColor Cyan
    if (Get-ScheduledTask -TaskName $HelperTaskName -ErrorAction SilentlyContinue) {
        try { Stop-ScheduledTask -TaskName $HelperTaskName -ErrorAction SilentlyContinue } catch {}
        try { Unregister-ScheduledTask -TaskName $HelperTaskName -Confirm:$false -ErrorAction Stop } catch {}
        Write-Host "  - 已注销计划任务：$HelperTaskName"
    }
    Get-Process -Name 'vrdashboard_input_helper' -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Get-Process -Name 'vrdashboard_input_helper' -ErrorAction SilentlyContinue |
        Wait-Process -Timeout 5 -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 300

    $helperDir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'SteamVR-HDR-Fix'
    if (Test-Path -LiteralPath $helperDir) {
        Remove-Item -LiteralPath $helperDir -Recurse -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $helperDir) {
            Write-Host "  ! 无法完全删除 $helperDir（可能仍被占用），请重启后手动删除" -ForegroundColor Yellow
        } else {
            Write-Host "  - 已删除：$helperDir"
        }
    }
    if (Test-Path -LiteralPath $HelperRegKey) {
        Remove-Item -LiteralPath $HelperRegKey -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "  - 已删除注册表项：$HelperRegKey"
    }

    Write-Host '[2/4] 定位 SteamVR 目录...' -ForegroundColor Cyan
    $binDir = $null
    try {
        $binDir = Find-SteamVRBinDir
        Write-Host "  - 已定位：$binDir" -ForegroundColor Green
    } catch {
        Write-Host '  ! 未找到 SteamVR 目录，跳过 dxgi.dll / ini 的清理（提权组件已清理完毕）' -ForegroundColor Yellow
    }

    if ($binDir) {
        Get-Process -Name 'vrdashboard' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 1
    }

    Write-Host '[3/4] 正在移除补丁文件...' -ForegroundColor Cyan
    if (-not $binDir) {
        Write-Host '  - 跳过（无 SteamVR 目录）'
    } else {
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
    }

    Write-Host '[4/4] 清理完成。' -ForegroundColor Cyan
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
