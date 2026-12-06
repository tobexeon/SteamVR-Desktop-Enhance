// Shared product version metadata and startup banner helper for v1.1.0.
#pragma once

namespace ShrvVersion {

constexpr wchar_t kProductName[]     = L"SteamVR Desktop HDR Fix";
constexpr wchar_t kProductVersion[]  = L"1.1.0";
constexpr char    kProductNameA[]    = "SteamVR Desktop HDR Fix";
constexpr char    kProductVersionA[] = "1.1.0";

using LogPrintfFn = void (*)(const char* fmt, ...);

// Emits a single startup banner using the caller's logger (ProxyLog or HelperLog).
inline void LogVersionBanner(LogPrintfFn logFn, const wchar_t* component) {
    if (!logFn) return;
    logFn("%s %s (component=%ls)",
          kProductNameA,
          kProductVersionA,
          component ? component : L"unknown");
}

}  // namespace ShrvVersion
