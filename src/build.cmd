@echo off
setlocal
for %%E in (Enterprise Professional Community BuildTools) do (
    if exist "C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
        goto :found
    )
    if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files (x86)\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
        goto :found
    )
)
echo [Error] Visual Studio 2022 vcvars64.bat not found.
exit /b 1

:found
cd /d "%~dp0"
if not exist "..\files" mkdir "..\files"
ml64 /nologo /c /Fo proxy_asm.obj proxy_asm.asm
if errorlevel 1 exit /b 1
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /LD dxgi_proxy.cpp proxy_asm.obj /Fe:..\files\dxgi.dll /link /DEF:dxgi_proxy.def /OPT:REF /OPT:ICF
if errorlevel 1 exit /b 1
del /q proxy_asm.obj dxgi_proxy.obj ..\files\dxgi.lib ..\files\dxgi.exp 2>nul
echo BUILD_OK
