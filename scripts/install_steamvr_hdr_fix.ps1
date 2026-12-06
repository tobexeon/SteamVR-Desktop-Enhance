# SteamVR 桌面视图 HDR 颜色修复 - 一键安装脚本
# 仅部署透明代理 dxgi.dll（不修改 SteamVR 任何原版文件）及配置文件 steamvr_hdr_fix.ini
# 可选：部署「管理员窗口可操作」功能所需的提权辅助进程 + 计划任务

param(
    [switch]$EnableAdminInput,
    [switch]$DisableAdminInput
)

$ErrorActionPreference = 'Stop'

$HelperTaskName = 'SteamVRHdrFixInputHelper'
$HelperRegKey   = 'HKLM:\SOFTWARE\SteamVRHdrFix'

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

# 取交互桌面用户的账号名：安装器可能被「另一个管理员账号」提权运行，
# 而计划任务必须挂在真正登录的那个用户下才会随登录启动。
function Get-InteractiveUserName {
    try {
        $explorer = Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" -ErrorAction Stop |
                    Select-Object -First 1
        if ($explorer) {
            $owner = Invoke-CimMethod -InputObject $explorer -MethodName GetOwner -ErrorAction Stop
            if ($owner -and $owner.User) { return "$($owner.Domain)\$($owner.User)" }
        }
    } catch {}
    return [Security.Principal.WindowsIdentity]::GetCurrent().Name
}

function Set-IniValue {
    param([string]$Path, [string]$Section, [string]$Key, [string]$Value)

    $lines = @()
    if (Test-Path -LiteralPath $Path) {
        $lines = @(Get-Content -LiteralPath $Path -Encoding Unicode)
    }

    $out = New-Object System.Collections.Generic.List[string]
    $inSection = $false
    $sectionFound = $false
    $keyWritten = $false

    foreach ($line in $lines) {
        $trim = $line.Trim()
        if ($trim -match '^\[(.+)\]$') {
            if ($inSection -and -not $keyWritten) { $out.Add("$Key=$Value"); $keyWritten = $true }
            $inSection = ($matches[1] -ieq $Section)
            if ($inSection) { $sectionFound = $true }
            $out.Add($line)
            continue
        }
        if ($inSection -and $trim -match ('^\s*' + [regex]::Escape($Key) + '\s*=')) {
            $out.Add("$Key=$Value")
            $keyWritten = $true
            continue
        }
        $out.Add($line)
    }
    if ($inSection -and -not $keyWritten) { $out.Add("$Key=$Value"); $keyWritten = $true }
    if (-not $sectionFound) {
        $out.Add('')
        $out.Add("[$Section]")
        $out.Add("$Key=$Value")
    }

    Set-Content -LiteralPath $Path -Value $out -Encoding Unicode
}

function Remove-InputHelper {
    param([string]$HelperDir)

    if (Get-ScheduledTask -TaskName $HelperTaskName -ErrorAction SilentlyContinue) {
        try { Stop-ScheduledTask -TaskName $HelperTaskName -ErrorAction SilentlyContinue } catch {}
        try { Unregister-ScheduledTask -TaskName $HelperTaskName -Confirm:$false -ErrorAction Stop } catch {}
        Write-Host "  - 已移除计划任务：$HelperTaskName"
    }
    Get-Process -Name 'vrdashboard_input_helper' -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    # 只删辅助进程本体，保留目录（诊断工具也装在这里，用户选择「不启用」时不应被一起删掉）
    $helperExe = if ($HelperDir) { Join-Path $HelperDir 'vrdashboard_input_helper.exe' } else { $null }
    if ($helperExe -and (Test-Path -LiteralPath $helperExe)) {
        Remove-Item -LiteralPath $helperExe -Force -ErrorAction SilentlyContinue
        Write-Host "  - 已移除辅助进程：$helperExe"
    }
    if (Test-Path -LiteralPath $HelperRegKey) {
        Remove-Item -LiteralPath $HelperRegKey -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Install-InputHelper {
    param([string]$ModuleRoot, [string]$BinDir, [string]$IniPath)

    $srcExe = Join-Path $ModuleRoot 'files\vrdashboard_input_helper.exe'
    if (-not (Test-Path -LiteralPath $srcExe)) {
        Write-Host "  ! 未找到 $srcExe，跳过管理员输入功能。" -ForegroundColor Yellow
        Write-Host "    请重新运行 src\build.cmd 生成完整产物，或下载完整压缩包。" -ForegroundColor Yellow
        Set-IniValue -Path $IniPath -Section 'Input' -Key 'enable_admin_input' -Value '0'
        return
    }

    $helperDir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'SteamVR-HDR-Fix'
    $helperExe = Join-Path $helperDir 'vrdashboard_input_helper.exe'

    # 辅助进程必须以高完整性运行，若放在用户可写的 Steam 库目录里，
    # 任何普通进程都能替换它并借计划任务提权，因此固定放 Program Files。
    if (-not (Test-Path -LiteralPath $helperDir)) {
        New-Item -ItemType Directory -Path $helperDir -Force | Out-Null
    }
    Get-Process -Name 'vrdashboard_input_helper' -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 300
    Copy-Item -LiteralPath $srcExe -Destination $helperExe -Force
    Write-Host "  - 已部署辅助进程：$helperExe"

    # 白名单：只有这个路径下的 vrdashboard.exe 才能连上辅助进程（HKLM 对普通用户只读）
    $clientPath = Join-Path $BinDir 'vrdashboard.exe'
    if (-not (Test-Path -LiteralPath $HelperRegKey)) {
        New-Item -Path $HelperRegKey -Force | Out-Null
    }
    New-ItemProperty -Path $HelperRegKey -Name 'AllowedClientPath' -Value $clientPath `
        -PropertyType String -Force | Out-Null
    Write-Host "  - 已登记允许的客户端：$clientPath"

    $userName = Get-InteractiveUserName
    $action = New-ScheduledTaskAction -Execute $helperExe -WorkingDirectory $helperDir
    $trigger = New-ScheduledTaskTrigger -AtLogOn -User $userName
    $principal = New-ScheduledTaskPrincipal -UserId $userName -LogonType Interactive -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet `
        -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -ExecutionTimeLimit ([TimeSpan]::Zero) `
        -MultipleInstances IgnoreNew `
        -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
        -StartWhenAvailable

    Register-ScheduledTask -TaskName $HelperTaskName -Action $action -Trigger $trigger `
        -Principal $principal -Settings $settings -Force `
        -Description 'SteamVR 桌面视图 HDR 修复 - 管理员窗口输入辅助进程' | Out-Null
    Write-Host "  - 已注册计划任务：$HelperTaskName（用户 $userName，最高权限，登录自启）"

    Start-ScheduledTask -TaskName $HelperTaskName
    Start-Sleep -Milliseconds 800
    if (Get-Process -Name 'vrdashboard_input_helper' -ErrorAction SilentlyContinue) {
        Write-Host '  - 辅助进程已启动' -ForegroundColor Green
    } else {
        Write-Host '  ! 辅助进程未能启动，请查看任务计划程序与 %TEMP%\vrdashboard_input_helper.log' -ForegroundColor Yellow
    }

    Set-IniValue -Path $IniPath -Section 'Input' -Key 'enable_admin_input' -Value '1'
    Write-Host '  - 已在配置中启用 enable_admin_input=1'
}

# 纯字符串拼接路径，不经过 PowerShell 提供程序。
# 关键：$ErrorActionPreference='Stop' 时 Join-Path 遇到不存在的盘符（例如没有 F 盘的机器）
# 会抛终止错误，而本脚本必须能盲扫 C~G 盘，所以这里不能用 Join-Path。
function Join-ChildPath {
    param([string]$Base, [string]$Child)
    if ([string]::IsNullOrWhiteSpace($Base)) { return '' }
    return ($Base.TrimEnd('\') + '\' + $Child.TrimStart('\'))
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

    # 2. 检查常见盘符路径
    foreach ($drive in @('C', 'D', 'E', 'F', 'G')) {
        # 只探测真实存在的盘符（光驱盘符、未挂载的盘符跳过）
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
        if (Test-Path -LiteralPath (Join-ChildPath $manual 'vrdashboard.exe')) { return $manual }
        $sub = Join-ChildPath $manual 'bin\win64'
        if (Test-Path -LiteralPath (Join-ChildPath $sub 'vrdashboard.exe')) { return $sub }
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
    Write-Host "[1/5] 已定位 SteamVR 目录：$binDir" -ForegroundColor Green

    Write-Host '[2/5] 检查 SteamVR 桌面进程状态...' -ForegroundColor Cyan
    $running = @(Get-Process -Name 'vrdashboard','vrmonitor','vrserver','vrcompositor' -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        Write-Host '  - 检测到 SteamVR 正在运行，正在关闭 vrdashboard 以便更新文件...' -ForegroundColor Yellow
        Get-Process -Name 'vrdashboard' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 2
    }

    Write-Host '[3/5] 正在部署透明代理 dxgi.dll...' -ForegroundColor Cyan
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

    Write-Host '[4/5] 正在检查配置文件 steamvr_hdr_fix.ini...' -ForegroundColor Cyan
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

[Input]
; enable_admin_input:
;   0 = 关闭（默认）：桌面视图无法操作“以管理员身份运行”的窗口（Windows UIPI 限制）
;   1 = 启用：通过高完整性辅助进程转发输入，桌面视图可以正常点击/输入管理员窗口
;   需要先运行本安装脚本并同意部署辅助进程，否则此项无效（日志会提示 helper not reachable）
enable_admin_input=0
"@
        Set-Content -LiteralPath $dstIni -Value $defaultIni -Encoding Unicode
        Write-Host "  - 已创建默认配置（UTF-16 LE）：$dstIni"
    }

    Write-Host '[5/5] 管理员窗口输入功能（可选）...' -ForegroundColor Cyan
    Write-Host ''
    Write-Host '  说明：SteamVR 桌面视图运行在普通权限下，Windows 的 UIPI 机制会拦截'
    Write-Host '        发往“以管理员身份运行”窗口的鼠标键盘输入，所以任务管理器、'
    Write-Host '        管理员 cmd 等窗口目前只能看不能点。'
    Write-Host '  启用后：安装一个高完整性常驻辅助进程（计划任务，登录自启，不弹 UAC），'
    Write-Host '        仅转发真正发往管理员窗口的那部分输入，普通窗口与游戏完全不受影响。'
    Write-Host ''
    Write-Host '  代价：系统中会多一个常驻的提权进程，并写入计划任务与 HKLM 注册表项，'
    Write-Host '        卸载脚本会完整清除。' -ForegroundColor DarkGray
    Write-Host ''

    $helperDir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'SteamVR-HDR-Fix'
    $wantInput = $false
    if ($EnableAdminInput) {
        $wantInput = $true
    } elseif ($DisableAdminInput) {
        $wantInput = $false
    } else {
        $answer = Read-Host '  是否启用「可操作管理员窗口」功能？[y/N]（推荐输入 y 启用）'
        $wantInput = ($answer -match '^\s*(y|yes|是)\s*$')
    }

    if ($wantInput) {
        Install-InputHelper -ModuleRoot $moduleRoot -BinDir $binDir -IniPath $dstIni
    } else {
        Remove-InputHelper -HelperDir $helperDir
        Set-IniValue -Path $dstIni -Section 'Input' -Key 'enable_admin_input' -Value '0'
        Write-Host '  - 未启用管理员窗口输入功能（enable_admin_input=0）'
    }

    $srcDiag = Join-Path $moduleRoot 'files\steamvr_hdr_fix_diag.exe'
    $dstDiag = Join-Path $helperDir 'steamvr_hdr_fix_diag.exe'
    if (Test-Path -LiteralPath $srcDiag) {
        if (-not (Test-Path -LiteralPath $helperDir)) {
            New-Item -ItemType Directory -Path $helperDir -Force | Out-Null
        }
        Copy-Item -LiteralPath $srcDiag -Destination $dstDiag -Force
        Write-Host "  - 已部署诊断工具：$dstDiag"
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
    if ($wantInput) {
        Write-Host '  4. 管理员窗口输入辅助进程日志：%TEMP%\vrdashboard_input_helper.log'
        Write-Host '     如需临时关闭该功能，把 ini 里的 enable_admin_input 改成 0 即可（2 秒内生效）。'
    }
    if (Test-Path -LiteralPath $dstDiag) {
        Write-Host ''
        Write-Host '-------------------- 安装后自检结果 --------------------' -ForegroundColor Cyan
        & $dstDiag --steamvr $binDir
        $global:LASTEXITCODE = 0
        Write-Host '--------------------------------------------------------' -ForegroundColor Cyan
    }
    Write-Host ''
} catch {
    Write-Host ''
    Write-Host "[错误] 安装失败：$($_.Exception.Message)" -ForegroundColor Red
    Write-Host ''
    Read-Host '按回车键退出'
    exit 1
}

Read-Host '按回车键退出'
