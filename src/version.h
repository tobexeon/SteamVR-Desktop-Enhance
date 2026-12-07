// Shared product version metadata and startup banner helper for v2.0.1.
#pragma once

namespace ShrvVersion {

constexpr wchar_t kProductName[]     = L"SteamVR Desktop Enhance";
constexpr wchar_t kProductVersion[]  = L"2.0.1";
constexpr char    kProductNameA[]    = "SteamVR Desktop Enhance";
constexpr char    kProductVersionA[] = "2.0.1";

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
