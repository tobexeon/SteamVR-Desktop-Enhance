@echo off
setlocal
cd /d "%~dp0"

rem ---------------------------------------------------------------------------
rem Locate a Visual Studio C++ toolchain. vswhere handles every edition and the
rem standalone Build Tools (e.g. VS 18 BuildTools with MSVC 14.51), the manual
rem probe below is only a fallback for machines without the installer service.
rem ---------------------------------------------------------------------------
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)

if not defined VCVARS (
    for %%E in (Enterprise Professional Community BuildTools) do (
        if not defined VCVARS if exist "C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
        )
        if not defined VCVARS if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)

if not defined VCVARS (
    echo [Error] Visual Studio C++ build tools not found.
    echo         Install "Desktop development with C++" or the Build Tools and retry.
    exit /b 1
)

call "%VCVARS%"
if errorlevel 1 exit /b 1

if not exist "..\files" mkdir "..\files"

rem ---------------------------------------------------------------------------
rem /Brepro keeps the build reproducible: the linker no longer stamps the PE
rem header and debug directory with the current time, so the same sources always
rem produce byte-identical binaries and a published SHA256 stays verifiable.
rem ---------------------------------------------------------------------------

rem ---------------------------------------------------------------------------
rem 1) dxgi.dll - the transparent proxy (HDR tone mapping + input forwarding)
rem ---------------------------------------------------------------------------
ml64 /nologo /c /Fo proxy_asm.obj proxy_asm.asm
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /guard:cf /LD ^
   dxgi_proxy.cpp input_forward.cpp proxy_asm.obj ^
   /Fe:..\files\dxgi.dll ^
   /link /DEF:dxgi_proxy.def /OPT:REF /OPT:ICF /Brepro
if errorlevel 1 exit /b 1

rem ---------------------------------------------------------------------------
rem 2) sde_input_helper.exe - high integrity input helper
rem    (no /MT runtime dependency, no console window, DPI unaware manifest)
rem ---------------------------------------------------------------------------
rc /nologo /fo input_helper.res input_helper.rc
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /guard:cf ^
   input_helper.cpp input_helper.res ^
   /Fe:..\files\sde_input_helper.exe ^
   /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /Brepro user32.lib advapi32.lib wintrust.lib crypt32.lib
if errorlevel 1 exit /b 1

rem ---------------------------------------------------------------------------
rem 3) sde_diag.exe - read-only console diagnostic tool
rem ---------------------------------------------------------------------------
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /guard:cf ^
   input_diag.cpp ^
   /Fe:..\files\sde_diag.exe ^
   /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /Brepro advapi32.lib
if errorlevel 1 exit /b 1

rem ---------------------------------------------------------------------------
rem 4) sde_service.exe - UAC guard service (LocalSystem, no IPC, registry only)
rem ---------------------------------------------------------------------------
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /guard:cf ^
   sde_service.cpp ^
   /Fe:..\files\sde_service.exe ^
   /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF /Brepro advapi32.lib
if errorlevel 1 exit /b 1

del /q proxy_asm.obj dxgi_proxy.obj input_forward.obj input_helper.obj input_helper.res input_diag.obj sde_service.obj 2>nul
del /q ..\files\dxgi.lib ..\files\dxgi.exp 2>nul
echo BUILD_OK
