// SteamVR Desktop Enhance - read-only installation & elevated-input diagnostic tool.
//
// Performs non-destructive checks across the proxy DLL, INI config, HKLM
// whitelist, %ProgramFiles% helper binary, running process list, Scheduled Task
// XML, and recent log files so users can pinpoint issues without wearing an HMD.
//
// Security note: strictly read-only. Never injects input, never modifies files
// or registry, never weakens helper client authentication.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

#include "input_ipc.h"
#include "version.h"

#pragma comment(lib, "advapi32.lib")

namespace {

enum class CheckStatus {
    Ok,
    Warn,
    Fail,
};

struct DiagOptions {
    std::wstring steamvrOverride;
    bool verbose = false;
    bool showHelp = false;
};

struct LogSummary {
    bool proxyLogExists = false;
    bool helperLogExists = false;

    bool iatPatched = false;
    bool firstIntercepted = false;
    bool pipeConnected = false;
    bool helperNotReachable = false;
    bool hdrActive = false;

    bool helperStarted = false;
    bool clientVerified = false;
    bool clientRejected = false;
    bool firstBatchInjected = false;
    int  releasedTrackedCount = 0;
};

// ---------------------------------------------------------------------------
// Console output (handles both interactive TTY Unicode and redirected pipes)
// ---------------------------------------------------------------------------

void PrintLineW(const std::wstring& line) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE || !hOut) return;

    std::wstring full = line + L"\r\n";
    DWORD mode = 0;
    if (GetConsoleMode(hOut, &mode)) {
        DWORD written = 0;
        WriteConsoleW(hOut, full.c_str(), static_cast<DWORD>(full.size()), &written, nullptr);
        return;
    }

    UINT cp = GetConsoleOutputCP();
    if (cp == 0) cp = CP_ACP;
    int len = WideCharToMultiByte(cp, 0, full.c_str(), static_cast<int>(full.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return;
    std::string mb(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(cp, 0, full.c_str(), static_cast<int>(full.size()), &mb[0], len, nullptr, nullptr);
    DWORD written = 0;
    WriteFile(hOut, mb.data(), static_cast<DWORD>(mb.size()), &written, nullptr);
}

void PrintfLine(const wchar_t* fmt, ...) {
    wchar_t buf[2048] = {};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    PrintLineW(buf);
}

const wchar_t* StatusTag(CheckStatus s) {
    switch (s) {
        case CheckStatus::Ok:   return L"[ OK ]";
        case CheckStatus::Warn: return L"[WARN]";
        case CheckStatus::Fail: return L"[FAIL]";
    }
    return L"[????]";
}

void PrintCheck(CheckStatus status, const wchar_t* label, const std::wstring& detail,
                const std::wstring& advice = L"") {
    PrintfLine(L"%ls %-18ls %ls", StatusTag(status), label, detail.c_str());
    if (!advice.empty()) {
        PrintfLine(L"       -> %ls", advice.c_str());
    }
}

// ---------------------------------------------------------------------------
// Small Win32 / string utilities
// ---------------------------------------------------------------------------

bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring ParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : path.substr(0, pos);
}

bool EndsWithCaseInsensitive(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    return _wcsicmp(s.c_str() + (s.size() - suffix.size()), suffix.c_str()) == 0;
}

std::wstring ToLowerW(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return s;
}

std::string ToLowerA(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

std::wstring Utf8OrAcpToWide(const std::string& bytes) {
    if (bytes.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                  static_cast<int>(bytes.size()), nullptr, 0);
    UINT cp = CP_UTF8;
    if (len <= 0) {
        cp = CP_ACP;
        len = MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    }
    if (len <= 0) return L"";
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], len);
    return out;
}

bool ReadRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, std::wstring& out) {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ, nullptr, buf, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    out.assign(buf);
    return !out.empty();
}

std::wstring GetProgramFilesDir() {
    wchar_t buf[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"ProgramFiles", buf, MAX_PATH) > 0) {
        return std::wstring(buf);
    }
    return L"C:\\Program Files";
}

bool ReadFileTailBytes(const std::wstring& path, size_t maxBytes, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0) {
        CloseHandle(h);
        return sz.QuadPart == 0;
    }

    uint64_t toRead = static_cast<uint64_t>(sz.QuadPart);
    if (toRead > maxBytes) {
        LARGE_INTEGER off{};
        off.QuadPart = sz.QuadPart - static_cast<LONGLONG>(maxBytes);
        SetFilePointerEx(h, off, nullptr, FILE_BEGIN);
        toRead = maxBytes;
    }

    out.resize(static_cast<size_t>(toRead));
    DWORD read = 0;
    bool ok = ReadFile(h, &out[0], static_cast<DWORD>(toRead), &read, nullptr) != FALSE;
    CloseHandle(h);
    if (!ok) {
        out.clear();
        return false;
    }
    out.resize(read);
    return true;
}

// ---------------------------------------------------------------------------
// Check 1: Locate SteamVR\bin\win64
// ---------------------------------------------------------------------------

bool ValidateSteamVRBinDir(const std::wstring& candidate, std::wstring& outBinDir) {
    if (candidate.empty()) return false;
    std::wstring trimmed = candidate;
    while (!trimmed.empty() && (trimmed.back() == L'\\' || trimmed.back() == L'/')) {
        trimmed.pop_back();
    }
    if (FileExists(trimmed + L"\\vrdashboard.exe")) {
        outBinDir = trimmed;
        return true;
    }
    std::wstring sub = trimmed + L"\\bin\\win64";
    if (FileExists(sub + L"\\vrdashboard.exe")) {
        outBinDir = sub;
        return true;
    }
    return false;
}

void ExtractLibraryVdfPaths(const std::wstring& vdfPath, std::vector<std::wstring>& outLibs) {
    std::string raw;
    if (!ReadFileTailBytes(vdfPath, 512 * 1024, raw) || raw.empty()) return;

    size_t pos = 0;
    while (pos < raw.size()) {
        size_t eol = raw.find('\n', pos);
        if (eol == std::string::npos) eol = raw.size();
        std::string line = raw.substr(pos, eol - pos);
        pos = eol + 1;

        std::string lower = ToLowerA(line);
        size_t keyPos = lower.find("\"path\"");
        if (keyPos == std::string::npos) continue;

        size_t q1 = line.find('"', keyPos + 6);
        if (q1 == std::string::npos) continue;
        size_t q2 = line.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 <= q1 + 1) continue;

        std::string val = line.substr(q1 + 1, q2 - q1 - 1);
        std::string unescaped;
        unescaped.reserve(val.size());
        for (size_t i = 0; i < val.size(); ++i) {
            if (val[i] == '\\' && i + 1 < val.size() && val[i + 1] == '\\') {
                unescaped.push_back('\\');
                ++i;
            } else {
                unescaped.push_back(val[i]);
            }
        }
        outLibs.push_back(Utf8OrAcpToWide(unescaped));
    }
}

bool LocateSteamVRBinDir(const DiagOptions& opts, std::wstring& outBinDir, std::wstring& outSource) {
    if (!opts.steamvrOverride.empty()) {
        outSource = L"--steamvr";
        return ValidateSteamVRBinDir(opts.steamvrOverride, outBinDir);
    }

    std::wstring allowed;
    if (ReadRegString(HKEY_LOCAL_MACHINE, ShrvInput::kRegKeyPath, ShrvInput::kRegAllowedClient, allowed)) {
        if (EndsWithCaseInsensitive(allowed, L"\\vrdashboard.exe")) {
            std::wstring candidate = ParentDir(allowed);
            if (ValidateSteamVRBinDir(candidate, outBinDir)) {
                outSource = L"HKLM AllowedClientPath";
                return true;
            }
        }
    }

    std::vector<std::wstring> steamRoots;
    std::wstring val;
    if (ReadRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", val)) {
        for (wchar_t& c : val) if (c == L'/') c = L'\\';
        steamRoots.push_back(val);
    }
    if (ReadRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", val) ||
        ReadRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", val)) {
        for (wchar_t& c : val) if (c == L'/') c = L'\\';
        steamRoots.push_back(val);
    }

    for (const std::wstring& root : steamRoots) {
        if (ValidateSteamVRBinDir(root + L"\\steamapps\\common\\SteamVR", outBinDir)) {
            outSource = L"Steam registry";
            return true;
        }
        std::vector<std::wstring> libs;
        ExtractLibraryVdfPaths(root + L"\\steamapps\\libraryfolders.vdf", libs);
        for (const std::wstring& lib : libs) {
            if (ValidateSteamVRBinDir(lib + L"\\steamapps\\common\\SteamVR", outBinDir)) {
                outSource = L"libraryfolders.vdf";
                return true;
            }
        }
    }

    return false;
}

// ---------------------------------------------------------------------------
// Check 2: Proxy dxgi.dll signature (UTF-16LE "STEAMVR_HDR_PROXY_FORCE")
// ---------------------------------------------------------------------------

bool CheckFileContainsProxySignature(const std::wstring& path, uint64_t* outSize, SYSTEMTIME* outLocalTime) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    if (outSize) *outSize = static_cast<uint64_t>(sz.QuadPart);

    if (outLocalTime) {
        FILETIME ftWrite{}, ftLocal{};
        if (GetFileTime(h, nullptr, nullptr, &ftWrite) && FileTimeToLocalFileTime(&ftWrite, &ftLocal)) {
            FileTimeToSystemTime(&ftLocal, outLocalTime);
        }
    }

    static const wchar_t kMarker[] = L"STEAMVR_HDR_PROXY_FORCE";
    constexpr size_t kMarkerBytes = (sizeof(kMarker) / sizeof(wchar_t) - 1) * sizeof(wchar_t);
    const uint8_t* needle = reinterpret_cast<const uint8_t*>(kMarker);

    constexpr size_t kChunk = 256 * 1024;
    std::vector<uint8_t> buf(kChunk + kMarkerBytes);
    size_t carry = 0;
    bool found = false;

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(h, buf.data() + carry, static_cast<DWORD>(kChunk), &read, nullptr) || read == 0) {
            break;
        }
        const size_t total = carry + read;
        if (total >= kMarkerBytes) {
            for (size_t i = 0; i <= total - kMarkerBytes; ++i) {
                if (memcmp(buf.data() + i, needle, kMarkerBytes) == 0) {
                    found = true;
                    break;
                }
            }
            if (found) break;
            carry = kMarkerBytes - 1;
            memmove(buf.data(), buf.data() + total - carry, carry);
        } else {
            carry = total;
        }
    }

    CloseHandle(h);
    return found;
}

// ---------------------------------------------------------------------------
// Check 5: Enumerate helper processes via Toolhelp32 + QueryFullProcessImageNameW
// ---------------------------------------------------------------------------

struct HelperProcessInfo {
    DWORD pid = 0;
    DWORD sessionId = 0;
    std::wstring imagePath;
    bool pathReadable = false;
};

std::vector<HelperProcessInfo> FindRunningHelpers() {
    std::vector<HelperProcessInfo> result;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return result;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"sde_input_helper.exe") != 0) continue;
            HelperProcessInfo info;
            info.pid = pe.th32ProcessID;
            ProcessIdToSessionId(pe.th32ProcessID, &info.sessionId);

            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (proc) {
                wchar_t path[MAX_PATH * 2] = {};
                DWORD len = _countof(path);
                if (QueryFullProcessImageNameW(proc, 0, path, &len)) {
                    info.imagePath.assign(path, len);
                    info.pathReadable = true;
                }
                CloseHandle(proc);
            }
            result.push_back(info);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return result;
}

// ---------------------------------------------------------------------------
// Check 6: Query Scheduled Task XML via schtasks.exe stdout pipe (no temp file)
// ---------------------------------------------------------------------------

struct TaskQueryResult {
    bool querySucceeded = false;
    bool exists = false;
    bool enabled = false;
    bool highest = false;
    DWORD exitCode = 1;
};

std::wstring DecodeTaskXml(const std::string& bytes) {
    if (bytes.size() >= 2 &&
        static_cast<uint8_t>(bytes[0]) == 0xFF &&
        static_cast<uint8_t>(bytes[1]) == 0xFE) {
        size_t wcharCount = (bytes.size() - 2) / sizeof(wchar_t);
        std::wstring w(wcharCount, L'\0');
        memcpy(&w[0], bytes.data() + 2, wcharCount * sizeof(wchar_t));
        return w;
    }
    // Heuristic for BOM-less UTF-16LE XML ("<?xml" -> '<',0,'?',0,'x',0...)
    if (bytes.size() >= 6 && bytes[1] == '\0' && bytes[3] == '\0' && bytes[5] == '\0') {
        size_t wcharCount = bytes.size() / sizeof(wchar_t);
        std::wstring w(wcharCount, L'\0');
        memcpy(&w[0], bytes.data(), wcharCount * sizeof(wchar_t));
        return w;
    }
    return Utf8OrAcpToWide(bytes);
}

TaskQueryResult QueryScheduledTaskXml() {
    TaskQueryResult res;

    wchar_t sysDir[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sysDir, MAX_PATH)) return res;
    std::wstring exe = std::wstring(sysDir) + L"\\schtasks.exe";

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return res;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    wchar_t cmdLine[] = L"schtasks.exe /query /tn \"SteamVRDesktopEnhanceInput\" /xml ONE";
    PROCESS_INFORMATION pi{};
    BOOL launched = CreateProcessW(exe.c_str(), cmdLine, nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);

    // Close parent's write handle immediately so ReadFile observes EOF on exit.
    CloseHandle(writePipe);

    if (!launched) {
        CloseHandle(readPipe);
        return res;
    }

    std::string rawOut;
    char buf[4096];
    DWORD bytesRead = 0;
    while (ReadFile(readPipe, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
        if (rawOut.size() < 256 * 1024) {
            rawOut.append(buf, bytesRead);
        }
    }
    CloseHandle(readPipe);

    WaitForSingleObject(pi.hProcess, 5000);
    GetExitCodeProcess(pi.hProcess, &res.exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    res.querySucceeded = true;
    if (res.exitCode != 0) return res;

    std::wstring xmlLower = ToLowerW(DecodeTaskXml(rawOut));
    res.exists = xmlLower.find(L"<task") != std::wstring::npos;

    // Task Scheduler 的 <Settings><Enabled> 默认值是 true，而 Register-ScheduledTask
    // 生成的 XML 通常根本不写这个节点。所以不能要求「显式存在 <Enabled>true</Enabled>」，
    // 否则一个正常运行的任务会被误判为已禁用。只有 <Settings> 段内显式出现 false 才算禁用；
    // 触发器自身的 <Enabled> 是另一回事（禁用触发器不等于禁用任务），不能拿来判定。
    bool enabled = true;
    const size_t settingsBegin = xmlLower.find(L"<settings>");
    if (settingsBegin != std::wstring::npos) {
        size_t settingsEnd = xmlLower.find(L"</settings>", settingsBegin);
        if (settingsEnd == std::wstring::npos) settingsEnd = xmlLower.size();
        const std::wstring settings = xmlLower.substr(settingsBegin, settingsEnd - settingsBegin);
        const size_t flag = settings.find(L"<enabled>");
        if (flag != std::wstring::npos) {
            const size_t valueBegin = flag + 9;  // strlen("<enabled>")
            const size_t valueEnd = settings.find(L"</enabled>", valueBegin);
            if (valueEnd != std::wstring::npos) {
                const std::wstring value = settings.substr(valueBegin, valueEnd - valueBegin);
                enabled = value.find(L"false") == std::wstring::npos;
            }
        }
    }
    res.enabled = enabled;

    res.highest = xmlLower.find(L"<runlevel>highestavailable</runlevel>") != std::wstring::npos;
    return res;
}

// ---------------------------------------------------------------------------
// Check 7: Log file inspection (tail 64 KB)
// ---------------------------------------------------------------------------

LogSummary InspectLogs(std::wstring& outProxyLogPath, std::wstring& outHelperLogPath) {
    LogSummary s;
    wchar_t tempDir[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, tempDir)) return s;

    outProxyLogPath = std::wstring(tempDir) + L"steamvr_desktop_enhance.log";
    outHelperLogPath = std::wstring(tempDir) + L"steamvr_desktop_enhance_helper.log";

    std::string raw;
    if (ReadFileTailBytes(outProxyLogPath, 64 * 1024, raw)) {
        s.proxyLogExists = true;
        // 日志跨进程、跨版本追加，只统计「最近一次 vrdashboard 会话」的内容。
        // 否则上一次运行（甚至上一版构建）留下的关键字会让结论完全失真。
        static const char kSessionMarker[] = "Input forward: initialized";
        const size_t lastSession = raw.rfind(kSessionMarker);
        const std::string view = (lastSession == std::string::npos) ? raw : raw.substr(lastSession);
        s.iatPatched = view.find("SendInput IAT hooked in") != std::string::npos ||
                       view.find("IAT SendInput patched") != std::string::npos;
        s.firstIntercepted = view.find("first intercepted call") != std::string::npos;
        s.pipeConnected = view.find("connected to helper") != std::string::npos;
        s.helperNotReachable = view.find("helper not reachable") != std::string::npos;
        s.hdrActive = view.find("DuplicateOutput1(FP16/10bit) succeeded") != std::string::npos;
    }

    if (ReadFileTailBytes(outHelperLogPath, 64 * 1024, raw)) {
        s.helperLogExists = true;
        s.helperStarted = raw.find("Helper starting") != std::string::npos;
        s.clientVerified = raw.find("Client verified") != std::string::npos;
        s.firstBatchInjected = raw.find("First batch injected") != std::string::npos ||
                               raw.find("batches injected") != std::string::npos;

        size_t pos = 0;
        while ((pos = raw.find("Client ", pos)) != std::string::npos) {
            size_t eol = raw.find('\n', pos);
            std::string line = raw.substr(pos, (eol == std::string::npos) ? raw.size() - pos : eol - pos);
            if (line.find("rejected") != std::string::npos) {
                s.clientRejected = true;
                break;
            }
            pos += 7;
        }

        pos = 0;
        while ((pos = raw.find("Released ", pos)) != std::string::npos) {
            size_t eol = raw.find('\n', pos);
            std::string line = raw.substr(pos, (eol == std::string::npos) ? raw.size() - pos : eol - pos);
            if (line.find("tracked input") != std::string::npos) {
                ++s.releasedTrackedCount;
            }
            pos += 9;
        }
    }

    return s;
}

// ---------------------------------------------------------------------------
// Argument parsing
// ---------------------------------------------------------------------------

bool ParseArgs(int argc, wchar_t** argv, DiagOptions& opts) {
    for (int i = 1; i < argc; ++i) {
        const wchar_t* arg = argv[i];
        if (_wcsicmp(arg, L"--verbose") == 0 || _wcsicmp(arg, L"-v") == 0) {
            opts.verbose = true;
        } else if (_wcsicmp(arg, L"--help") == 0 || _wcsicmp(arg, L"-h") == 0 || _wcsicmp(arg, L"/?") == 0) {
            opts.showHelp = true;
        } else if (_wcsicmp(arg, L"--steamvr") == 0 || _wcsicmp(arg, L"-steamvr") == 0) {
            if (i + 1 >= argc) {
                PrintLineW(L"Error: --steamvr requires a directory argument.");
                return false;
            }
            opts.steamvrOverride = argv[++i];
        } else if (_wcsnicmp(arg, L"--steamvr=", 10) == 0) {
            opts.steamvrOverride = arg + 10;
        } else {
            PrintfLine(L"Unknown option: %ls", arg);
            return false;
        }
    }
    return true;
}

void PrintUsage() {
    PrintLineW(L"Usage: sde_diag.exe [--steamvr <path>] [--verbose] [--help]");
    PrintLineW(L"  --steamvr <path>  Override SteamVR directory (root or bin\\win64)");
    PrintLineW(L"  --verbose         Print full resolved paths, timestamps, and log details");
    PrintLineW(L"Exit codes: 0 = READY, 1 = FAIL detected, 2 = WARN only");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    DiagOptions opts;
    if (!ParseArgs(argc, argv, opts)) {
        PrintUsage();
        return 1;
    }
    if (opts.showHelp) {
        PrintfLine(L"%ls %ls - Diagnostic Tool", ShrvVersion::kProductName, ShrvVersion::kProductVersion);
        PrintUsage();
        return 0;
    }

    PrintfLine(L"================================================================");
    PrintfLine(L"  %ls %ls - Diagnostic Report", ShrvVersion::kProductName, ShrvVersion::kProductVersion);
    PrintfLine(L"================================================================");

    // 1. Locate SteamVR
    std::wstring binDir, locateSource;
    const bool steamvrFound = LocateSteamVRBinDir(opts, binDir, locateSource);
    if (steamvrFound) {
        std::wstring msg = L"Found (" + locateSource + L")";
        if (opts.verbose) msg += L": " + binDir;
        PrintCheck(CheckStatus::Ok, L"SteamVR", msg);
    } else {
        PrintCheck(CheckStatus::Fail, L"SteamVR",
                   L"Unable to locate SteamVR\\bin\\win64\\vrdashboard.exe",
                   L"Re-run with: sde_diag.exe --steamvr \"D:\\SteamLibrary\\steamapps\\common\\SteamVR\"");
    }

    // 2. Proxy DLL
    bool proxyOk = false;
    if (!steamvrFound) {
        PrintCheck(CheckStatus::Fail, L"Proxy dxgi.dll", L"Skipped (SteamVR directory unknown)");
    } else {
        std::wstring dllPath = binDir + L"\\dxgi.dll";
        if (!FileExists(dllPath)) {
            PrintCheck(CheckStatus::Fail, L"Proxy dxgi.dll", L"Missing in SteamVR\\bin\\win64",
                       L"Run the installer to deploy dxgi.dll.");
        } else {
            uint64_t dllSize = 0;
            SYSTEMTIME st{};
            bool ours = CheckFileContainsProxySignature(dllPath, &dllSize, &st);
            wchar_t meta[128] = {};
            swprintf_s(meta, L"%llu bytes, %04u-%02u-%02u %02u:%02u:%02u",
                       dllSize, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            if (ours) {
                proxyOk = true;
                std::wstring detail = std::wstring(L"Installed (") + meta + L")";
                if (opts.verbose) detail += L" [" + dllPath + L"]";
                PrintCheck(CheckStatus::Ok, L"Proxy dxgi.dll", detail);
            } else {
                PrintCheck(CheckStatus::Fail, L"Proxy dxgi.dll",
                           std::wstring(L"Third-party dxgi.dll present (") + meta + L")",
                           L"Re-run the installer to back it up and install our proxy.");
            }
        }
    }

    // 3. INI configuration
    bool adminInputEnabled = false;
    if (!steamvrFound) {
        PrintCheck(CheckStatus::Warn, L"INI Config", L"Skipped (SteamVR directory unknown)");
    } else {
        std::wstring iniPath = binDir + L"\\steamvr_desktop_enhance.ini";
        if (!FileExists(iniPath)) {
            PrintCheck(CheckStatus::Warn, L"INI Config", L"steamvr_desktop_enhance.ini missing (using built-in defaults)",
                       L"Run the installer to generate steamvr_desktop_enhance.ini.");
        } else {
            int enabledVal = GetPrivateProfileIntW(L"Input", L"enable_admin_input", 0, iniPath.c_str());
            int hdrMode = GetPrivateProfileIntW(L"HDR", L"tone_map_mode", 0, iniPath.c_str());
            adminInputEnabled = (enabledVal != 0);
            wchar_t buf[128] = {};
            swprintf_s(buf, L"enable_admin_input=%d, tone_map_mode=%d", enabledVal, hdrMode);
            std::wstring detail = buf;
            if (opts.verbose) detail += L" [" + iniPath + L"]";
            if (adminInputEnabled) {
                PrintCheck(CheckStatus::Ok, L"INI Config", detail);
            } else {
                PrintCheck(CheckStatus::Warn, L"INI Config", detail + L" (elevated-window input disabled)",
                           L"Set enable_admin_input=1 under [Input] or re-run installer and answer 'y'.");
            }
        }
    }

    // 4. HKLM AllowedClientPath
    bool whitelistOk = false;
    std::wstring allowedClient;
    if (!ReadRegString(HKEY_LOCAL_MACHINE, ShrvInput::kRegKeyPath, ShrvInput::kRegAllowedClient, allowedClient)) {
        PrintCheck(adminInputEnabled ? CheckStatus::Fail : CheckStatus::Warn,
                   L"HKLM Whitelist",
                   L"HKLM\\SOFTWARE\\SteamVRDesktopEnhance\\AllowedClientPath not set",
                   adminInputEnabled ? L"Re-run the installer and enable admin-window input." : L"");
    } else if (!FileExists(allowedClient)) {
        PrintCheck(CheckStatus::Fail, L"HKLM Whitelist",
                   L"AllowedClientPath points to missing file: " + allowedClient,
                   L"Re-run the installer to update the path.");
    } else if (steamvrFound && _wcsicmp(allowedClient.c_str(), (binDir + L"\\vrdashboard.exe").c_str()) != 0) {
        PrintCheck(CheckStatus::Fail, L"HKLM Whitelist",
                   L"AllowedClientPath mismatches detected SteamVR: " + allowedClient,
                   L"Re-run the installer so HKLM matches your active SteamVR location.");
    } else {
        whitelistOk = true;
        PrintCheck(CheckStatus::Ok, L"HKLM Whitelist",
                   opts.verbose ? allowedClient : L"Matches SteamVR\\bin\\win64\\vrdashboard.exe");
    }

    // 5. Helper binary & running process
    std::wstring helperDir = GetProgramFilesDir() + L"\\SteamVR Desktop Enhance";
    std::wstring helperExe = helperDir + L"\\sde_input_helper.exe";
    const bool helperFileExists = FileExists(helperExe);
    std::vector<HelperProcessInfo> runningHelpers = FindRunningHelpers();

    DWORD mySession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mySession);

    bool helperRunningInSession = false;
    std::wstring helperProcDetail;
    for (const auto& hp : runningHelpers) {
        if (hp.sessionId == mySession) {
            helperRunningInSession = true;
            wchar_t pidBuf[64] = {};
            swprintf_s(pidBuf, L"running (pid=%lu, session=%lu)", hp.pid, hp.sessionId);
            helperProcDetail = pidBuf;
            if (opts.verbose && hp.pathReadable) {
                helperProcDetail += L" [" + hp.imagePath + L"]";
            }
            break;
        }
    }

    if (!helperFileExists) {
        PrintCheck(adminInputEnabled ? CheckStatus::Fail : CheckStatus::Warn,
                   L"Helper Binary",
                   L"Not installed at %ProgramFiles%\\SteamVR Desktop Enhance",
                   adminInputEnabled ? L"Re-run the installer and enable admin-window input." : L"");
    } else if (!helperRunningInSession) {
        PrintCheck(adminInputEnabled ? CheckStatus::Fail : CheckStatus::Warn,
                   L"Helper Process",
                   L"Binary present, but not running in current session",
                   adminInputEnabled ? L"Sign out/in, start task 'SteamVRDesktopEnhanceInput', or re-run installer." : L"");
    } else {
        PrintCheck(CheckStatus::Ok, L"Helper Process", helperProcDetail);
    }

    // 6. Scheduled task
    TaskQueryResult task = QueryScheduledTaskXml();
    if (!task.querySucceeded || task.exitCode != 0 || !task.exists) {
        PrintCheck(adminInputEnabled ? CheckStatus::Fail : CheckStatus::Warn,
                   L"Scheduled Task",
                   L"Task 'SteamVRDesktopEnhanceInput' not registered",
                   adminInputEnabled ? L"Re-run the installer and enable admin-window input." : L"");
    } else if (!task.enabled) {
        PrintCheck(CheckStatus::Fail, L"Scheduled Task",
                   L"Task exists but is disabled (<Enabled>false</Enabled>)",
                   L"Enable 'SteamVRDesktopEnhanceInput' in Task Scheduler or re-run installer.");
    } else if (!task.highest) {
        PrintCheck(CheckStatus::Fail, L"Scheduled Task",
                   L"Task is NOT set to Highest privileges (<RunLevel>!=HighestAvailable)",
                   L"Re-run the installer so the task runs with RunLevel=Highest.");
    } else {
        PrintCheck(CheckStatus::Ok, L"Scheduled Task",
                   L"Registered, enabled, RunLevel=HighestAvailable");
    }

    // 7. Logs
    std::wstring proxyLogPath, helperLogPath;
    LogSummary logs = InspectLogs(proxyLogPath, helperLogPath);

    if (!logs.proxyLogExists && !logs.helperLogExists) {
        PrintCheck(CheckStatus::Warn, L"Runtime Logs",
                   L"No logs found yet (SteamVR Desktop View has not run with this build)",
                   L"Launch SteamVR and open the Desktop View.");
    } else {
        wchar_t logMsg[256] = {};
        swprintf_s(logMsg,
                   L"IAT=%ls, firstCall=%ls, pipe=%ls, helperInjected=%ls%ls",
                   logs.iatPatched ? L"yes" : L"no",
                   logs.firstIntercepted ? L"yes" : L"no",
                   logs.pipeConnected ? L"connected" : (logs.helperNotReachable ? L"unreachable" : L"none"),
                   logs.firstBatchInjected ? L"yes" : L"no",
                   logs.clientRejected ? L", REJECTED!" : L"");

        CheckStatus logStatus = CheckStatus::Ok;
        std::wstring logAdvice;
        if (logs.clientRejected) {
            logStatus = CheckStatus::Fail;
            logAdvice = L"Helper rejected vrdashboard.exe (check AllowedClientPath & Valve signature in helper log).";
        } else if (adminInputEnabled && (!logs.iatPatched || !logs.firstBatchInjected)) {
            logStatus = CheckStatus::Warn;
            logAdvice = L"Open SteamVR Desktop View and click/type in an elevated window, then re-run diag.";
        }
        PrintCheck(logStatus, L"Runtime Logs", logMsg, logAdvice);

        if (opts.verbose) {
            PrintfLine(L"       proxy log : %ls (%ls, hdr=%ls)",
                       proxyLogPath.c_str(),
                       logs.proxyLogExists ? L"present" : L"absent",
                       logs.hdrActive ? L"FP16/10bit" : L"none/SDR");
            PrintfLine(L"       helper log: %ls (%ls, verified=%ls, cleanupReleases=%d)",
                       helperLogPath.c_str(),
                       logs.helperLogExists ? L"present" : L"absent",
                       logs.clientVerified ? L"yes" : L"no",
                       logs.releasedTrackedCount);
        }
    }

    // 8. Final verdict & exit code
    PrintLineW(L"----------------------------------------------------------------");
    int exitCode = 0;
    std::wstring verdict;
    std::wstring nextStep;

    if (!steamvrFound || !proxyOk) {
        verdict = L"NOT_INSTALLED";
        nextStep = L"Run the installer (as Administrator) to deploy dxgi.dll into SteamVR\\bin\\win64.";
        exitCode = 1;
    } else if (!adminInputEnabled) {
        verdict = L"DISABLED_BY_CONFIG";
        nextStep = L"HDR fix is active; admin-window input is OFF. Set enable_admin_input=1 or re-run installer with 'y' to enable.";
        exitCode = 2;
    } else if (!task.querySucceeded || task.exitCode != 0 || !task.exists || !task.enabled) {
        verdict = L"TASK_MISSING_OR_DISABLED";
        nextStep = L"Re-run the installer and choose 'y' to register and enable SteamVRDesktopEnhanceInput.";
        exitCode = 1;
    } else if (!task.highest) {
        verdict = L"TASK_NOT_HIGHEST";
        nextStep = L"Re-run the installer so SteamVRDesktopEnhanceInput runs with Highest privileges.";
        exitCode = 1;
    } else if (!whitelistOk || !helperFileExists) {
        verdict = L"HELPER_MISCONFIGURED";
        nextStep = L"Re-run the installer to repair %ProgramFiles%\\SteamVR Desktop Enhance and HKLM AllowedClientPath.";
        exitCode = 1;
    } else if (!helperRunningInSession) {
        verdict = L"HELPER_NOT_RUNNING";
        nextStep = L"Sign out and sign back in, or re-run the installer to start sde_input_helper.exe.";
        exitCode = 1;
    } else if (logs.clientRejected) {
        verdict = L"CLIENT_REJECTED";
        nextStep = L"Inspect %TEMP%\\steamvr_desktop_enhance_helper.log and re-run installer to align AllowedClientPath.";
        exitCode = 1;
    } else if (!logs.iatPatched || !logs.pipeConnected || !logs.firstBatchInjected) {
        verdict = L"NEVER_INJECTED";
        nextStep = L"Setup looks healthy. Start SteamVR, open Desktop View, click an elevated window (e.g. Task Manager), then re-run diag.";
        exitCode = 2;
    } else {
        verdict = L"READY";
        nextStep = L"All checks passed: HDR fix and elevated-window input forwarding are verified active.";
        exitCode = 0;
    }

    PrintfLine(L"VERDICT: %ls", verdict.c_str());
    PrintfLine(L"NEXT   : %ls", nextStep.c_str());
    return exitCode;
}
