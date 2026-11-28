@echo off
chcp 65001 >nul
set "SCRIPT=%~dp0scripts\uninstall_steamvr_hdr_fix.ps1"
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File', ('\"' + $env:SCRIPT + '\"'))"
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
)
