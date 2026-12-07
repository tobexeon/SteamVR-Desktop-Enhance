// Shared between dxgi_proxy.cpp and the input forwarding module, so that both
// halves of the proxy write to the same log file and can look up the module
// handle / process role.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

// Non-static on purpose: input_forward.cpp needs the module handle to locate
// steamvr_desktop_enhance.ini next to the DLL.
extern HMODULE g_selfModule;

// True only inside vrdashboard.exe (SteamVR desktop view host). DesktopPlus.exe
// sets g_isTargetProcess but not this flag: elevated input forwarding is
// deliberately limited to the process SteamVR itself ships.
extern bool g_isVrdashboard;

// Appends one line to %TEMP%\steamvr_desktop_enhance.log. No-op outside target processes.
// Never call this from a loader-lock callback (DLL notifications): it opens a
// file and takes a mutex.
void ProxyLog(const char* fmt, ...);
