param(
    [Parameter(Mandatory = $true)][string]$HelperExe,
    [string]$TaskName = 'SteamVRDesktopEnhanceInput'
)

$ErrorActionPreference = 'Stop'

$helperDir = Split-Path -Parent $HelperExe
if (-not (Test-Path -LiteralPath $HelperExe)) {
    throw "找不到输入辅助进程：$HelperExe"
}

# 计划任务必须挂在真正登录的那个用户下：安装程序可能被另一个管理员账户提权运行。
$userName = "$env:USERDOMAIN\$env:USERNAME"
try {
    $explorer = Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" -ErrorAction Stop |
                Select-Object -First 1
    if ($explorer) {
        $owner = Invoke-CimMethod -InputObject $explorer -MethodName GetOwner -ErrorAction Stop
        if ($owner -and $owner.User) { $userName = "$($owner.Domain)\$($owner.User)" }
    }
} catch { }

$action = New-ScheduledTaskAction -Execute $HelperExe -WorkingDirectory $helperDir
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $userName
$principal = New-ScheduledTaskPrincipal -UserId $userName -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet `
    -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -MultipleInstances IgnoreNew `
    -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
    -StartWhenAvailable

Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger `
    -Principal $principal -Settings $settings -Force | Out-Null

Start-ScheduledTask -TaskName $TaskName
Write-Host "已注册并启动计划任务：$TaskName（$userName，最高权限，登录自启）"
