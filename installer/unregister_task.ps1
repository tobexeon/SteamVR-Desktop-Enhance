param(
    [string]$TaskName = 'SteamVRDesktopEnhanceInput'
)

$ErrorActionPreference = 'SilentlyContinue'

if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
    Write-Host "已移除计划任务：$TaskName"
}

Get-Process -Name 'sde_input_helper', 'vrdashboard_input_helper' -ErrorAction SilentlyContinue |
    Stop-Process -Force -ErrorAction SilentlyContinue
