// SteamVR Desktop Enhance - UAC guard service.
//
// Why a service: suppressing the UAC consent prompt is an HKLM policy write, so
// something must hold administrator rights for the whole session. A scheduled
// task cannot react to SteamVR starting and stopping, and asking the user to
// approve a UAC prompt in order to disable UAC prompts is absurd.
//
// Scope is deliberately tiny. This service does exactly one thing: while SteamVR
// is running it sets ConsentPromptBehaviorAdmin to 0 ("elevate without
// prompting") and puts the previous value back when SteamVR exits. It does not
// accept IPC, does not launch processes, and never touches EnableLUA (which
// would require a reboot).
//
// Crash safety: the original value is persisted to HKLM before the change, so a
// service crash, a bugcheck or a power cut still leaves enough information for
// the next start to restore the exact previous state.
//
// Configuration lives in HKLM on purpose. A user-writable setting that lets a
// standard user switch off UAC prompts would itself be a privilege escalation.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#include "version.h"

namespace {

constexpr wchar_t kServiceName[]   = L"SteamVRDesktopEnhance";
constexpr wchar_t kServiceDisplay[] = L"SteamVR Desktop Enhance";
constexpr wchar_t kRegRoot[]       = L"SOFTWARE\\SteamVRDesktopEnhance";
constexpr wchar_t kUacKey[]        = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
constexpr wchar_t kCpaValue[]      = L"ConsentPromptBehaviorAdmin";

constexpr wchar_t kValMode[]     = L"UacGuardMode";             // 0 off, 1 while vrserver, 2 while vrdashboard
constexpr wchar_t kValActive[]   = L"UacGuardActive";           // 1 while we hold the override
constexpr wchar_t kValOriginal[] = L"UacGuardOriginal";         // previous ConsentPromptBehaviorAdmin
constexpr wchar_t kValExisted[]  = L"UacGuardOriginalExisted";  // 0 = value was absent before

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status{};
HANDLE g_stopEvent = nullptr;
CRITICAL_SECTION g_logLock;
bool g_logLockReady = false;
wchar_t g_logPath[MAX_PATH]{};

void Log(const char* fmt, ...) {
    if (g_logLockReady) EnterCriticalSection(&g_logLock);

    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath, L"a") == 0 && f) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fprintf(f, "\n");
        fclose(f);
    }

    if (g_logLockReady) LeaveCriticalSection(&g_logLock);
}

void InitLogPath() {
    wchar_t programData[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"ProgramData", programData, MAX_PATH);
    std::wstring dir = (n > 0 && n < MAX_PATH) ? std::wstring(programData) : std::wstring(L"C:\\ProgramData");
    dir += L"\\SteamVR Desktop Enhance";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\service.log";
    wcsncpy_s(g_logPath, path.c_str(), _TRUNCATE);

    // 1 MB cap, rotated in place: a service that runs for months must not fill the disk.
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(g_logPath, GetFileExInfoStandard, &fad)) {
        ULONGLONG size = (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        if (size > 1024 * 1024) {
            DeleteFileW(g_logPath);
        }
    }
}

bool ReadDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD* out) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    LSTATUS st = RegGetValueW(root, subKey, name, RRF_RT_REG_DWORD, &type, &value, &size);
    if (st != ERROR_SUCCESS) return false;
    if (out) *out = value;
    return true;
}

bool WriteDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = RegSetValueExW(key, name, 0, REG_DWORD,
                                reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

bool ProcessRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

DWORD ReadMode() {
    DWORD mode = 0;
    if (!ReadDword(HKEY_LOCAL_MACHINE, kRegRoot, kValMode, &mode)) return 0;
    if (mode > 2) mode = 0;
    return mode;
}

bool GuardActive() {
    DWORD active = 0;
    return ReadDword(HKEY_LOCAL_MACHINE, kRegRoot, kValActive, &active) && active != 0;
}

// Records the current value, marks the override active, then applies it. The
// order matters: everything needed to undo the change is on disk before the
// change itself happens.
bool ApplyGuard() {
    DWORD current = 0;
    const bool existed = ReadDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, &current);

    WriteDword(HKEY_LOCAL_MACHINE, kRegRoot, kValOriginal, existed ? current : 0);
    WriteDword(HKEY_LOCAL_MACHINE, kRegRoot, kValExisted, existed ? 1 : 0);
    WriteDword(HKEY_LOCAL_MACHINE, kRegRoot, kValActive, 1);

    if (!WriteDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, 0)) {
        WriteDword(HKEY_LOCAL_MACHINE, kRegRoot, kValActive, 0);
        Log("UacGuard: failed to write ConsentPromptBehaviorAdmin (err=%lu)", GetLastError());
        return false;
    }

    Log("UacGuard: ON (previous=%lu, existed=%d) - elevation no longer prompts", current, existed ? 1 : 0);
    return true;
}

// Puts the recorded state back. Called on SteamVR exit, on service stop, on
// uninstall, and once at startup in case the previous run never got to do it.
void RestoreGuard(const char* reason) {
    if (!GuardActive()) return;

    DWORD existed = 1;
    DWORD original = 0;
    ReadDword(HKEY_LOCAL_MACHINE, kRegRoot, kValExisted, &existed);
    ReadDword(HKEY_LOCAL_MACHINE, kRegRoot, kValOriginal, &original);

    bool ok = true;
    if (existed) {
        ok = WriteDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, original);
    } else {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kUacKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            LSTATUS st = RegDeleteValueW(key, kCpaValue);
            ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
            RegCloseKey(key);
        } else {
            ok = false;
        }
    }

    if (ok) {
        WriteDword(HKEY_LOCAL_MACHINE, kRegRoot, kValActive, 0);
        Log("UacGuard: OFF (%s) - restored previous state (value=%lu, existed=%lu)",
            reason ? reason : "?", original, existed);
    } else {
        // Keep UacGuardActive set so the next start retries instead of leaving
        // the machine silently unprotected.
        Log("UacGuard: restore FAILED (%s, err=%lu) - will retry on next start",
            reason ? reason : "?", GetLastError());
    }
}

bool SteamVrRunning(DWORD mode) {
    if (mode == 2) return ProcessRunning(L"vrdashboard.exe");
    return ProcessRunning(L"vrserver.exe");
}

DWORD WINAPI WorkerThread(LPVOID) {
    Log("Worker started (mode=%lu)", ReadMode());

    for (;;) {
        if (WaitForSingleObject(g_stopEvent, 2000) == WAIT_OBJECT_0) break;

        const DWORD mode = ReadMode();
        const bool shouldHold = (mode != 0) && SteamVrRunning(mode);
        const bool active = GuardActive();

        if (shouldHold && !active) {
            ApplyGuard();
        } else if (!shouldHold && active) {
            RestoreGuard(mode == 0 ? "guard disabled" : "SteamVR stopped");
        }
    }

    RestoreGuard("service stopping");
    Log("Worker stopped");
    return 0;
}

void SetStatus(DWORD state, DWORD exitCode = NO_ERROR, DWORD waitHint = 0) {
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = exitCode;
    g_status.dwWaitHint = waitHint;
    g_status.dwControlsAccepted = (state == SERVICE_START_PENDING) ? 0 : SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    if (g_statusHandle) SetServiceStatus(g_statusHandle, &g_status);
}

DWORD WINAPI ServiceControlHandler(DWORD control, DWORD, LPVOID, LPVOID) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetStatus(SERVICE_STOP_PENDING, NO_ERROR, 5000);
        if (g_stopEvent) SetEvent(g_stopEvent);
    }
    return NO_ERROR;
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, ServiceControlHandler, nullptr);
    if (!g_statusHandle) return;

    SetStatus(SERVICE_START_PENDING);
    InitLogPath();

    // A previous run may have died while holding the override.
    RestoreGuard("recovered from previous run");

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) {
        Log("CreateEvent failed (%lu)", GetLastError());
        SetStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
        return;
    }

    ShrvVersion::LogVersionBanner(Log, L"service");

    HANDLE worker = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
    if (!worker) {
        Log("CreateThread failed (%lu)", GetLastError());
        SetStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
        return;
    }

    SetStatus(SERVICE_RUNNING);
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;
    SetStatus(SERVICE_STOPPED);
}

// ---------------------------------------------------------------------------
// Install / uninstall / console helpers (used by the installer and for testing)
// ---------------------------------------------------------------------------

int InstallService() {
    wchar_t exe[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return 1;

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        printf("OpenSCManager failed: %lu\n", GetLastError());
        return 1;
    }

    SC_HANDLE svc = CreateServiceW(
        scm, kServiceName, kServiceDisplay,
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL, exe, nullptr, nullptr, nullptr, L"LocalSystem", nullptr);

    if (!svc) {
        const DWORD err = GetLastError();
        if (err == ERROR_SERVICE_EXISTS) {
            svc = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
            if (svc) {
                ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
                                     SERVICE_NO_CHANGE, exe, nullptr, nullptr, nullptr, nullptr, nullptr, kServiceDisplay);
                printf("Service already existed, config refreshed.\n");
            }
        }
        if (!svc) {
            printf("CreateService failed: %lu\n", err);
            CloseServiceHandle(scm);
            return 1;
        }
    } else {
        printf("Service created.\n");
    }

    SERVICE_DESCRIPTIONW desc{};
    desc.lpDescription = const_cast<LPWSTR>(
        L"Keeps the SteamVR desktop view able to drive elevated windows. Optionally suppresses the "
        L"UAC consent prompt while SteamVR runs and restores the previous setting afterwards.");
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    // Delayed auto-start: the service is not needed during boot and should not
    // compete with SteamVR's own start-up.
    SERVICE_DELAYED_AUTO_START_INFO delayed{TRUE};
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);

    StartServiceW(svc, 0, nullptr);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return 0;
}

int UninstallService() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return 1;

    SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        printf("Service not installed.\n");
        return 0;
    }

    SERVICE_STATUS st{};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 50 && st.dwCurrentState != SERVICE_STOPPED; ++i) {
        Sleep(100);
        if (!QueryServiceStatus(svc, &st)) break;
    }

    const bool ok = DeleteService(svc) != FALSE;
    printf(ok ? "Service removed.\n" : "DeleteService failed: %lu\n", GetLastError());
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok ? 0 : 1;
}

int RunConsole() {
    InitLogPath();
    RestoreGuard("recovered from previous run");
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) return 1;

    printf("Running in console mode. Ctrl+C to stop. Log: %ls\n", g_logPath);
    ShrvVersion::LogVersionBanner(Log, L"service");
    WorkerThread(nullptr);
    return 0;
}

// Applies the override, checks it landed, restores, and checks the value is back
// exactly as it was. Requires administrator rights. Used by the installer's
// smoke test and by support when a machine "does not seem to restore".
int RunSelfTest() {
    InitLogPath();

    DWORD before = 0;
    const bool existed = ReadDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, &before);
    printf("before : existed=%d value=%lu\n", existed ? 1 : 0, before);

    if (!ApplyGuard()) {
        printf("SELFTEST FAILED: could not apply\n");
        return 1;
    }

    DWORD during = 0;
    ReadDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, &during);
    printf("during : value=%lu\n", during);

    RestoreGuard("selftest");

    DWORD after = 0;
    const bool existedAfter = ReadDword(HKEY_LOCAL_MACHINE, kUacKey, kCpaValue, &after);
    printf("after  : existed=%d value=%lu\n", existedAfter ? 1 : 0, after);

    const bool ok = (during == 0) && (existedAfter == existed) && (!existed || after == before);
    printf(ok ? "SELFTEST OK\n" : "SELFTEST FAILED: state was not restored\n");
    return ok ? 0 : 1;
}

// Runs one of the bundled task scripts through 64-bit PowerShell.
//
// Why not let the installer call PowerShell directly: Inno Setup is a 32-bit
// process, so any "System32" path it passes to CreateProcess is redirected to
// SysWOW64, which has no WindowsPowerShell directory. This exe is 64-bit, so
// GetSystemDirectoryW hands back the real System32 and nothing is redirected.
int RunTaskScript(const wchar_t* scriptName, const wchar_t* extraArgs) {
    wchar_t selfDir[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, selfDir, MAX_PATH)) return 1;
    wchar_t* slash = wcsrchr(selfDir, L'\\');
    if (slash) *slash = 0;

    std::wstring script = std::wstring(selfDir) + L"\\" + scriptName;
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("Script not found: %ls\n", script.c_str());
        return 3;
    }

    wchar_t sysDir[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sysDir, MAX_PATH)) return 1;
    std::wstring ps = std::wstring(sysDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";

    std::wstring cmd = L"\"" + ps + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\"";
    if (extraArgs && *extraArgs) {
        cmd += L" ";
        cmd += extraArgs;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmd;
    if (!CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, selfDir, &si, &pi)) {
        printf("CreateProcess failed: %lu\n", GetLastError());
        return 4;
    }

    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    printf("Task script %ls exited with %lu\n", scriptName, code);
    return static_cast<int>(code);
}

int TaskInstall() {
    wchar_t selfDir[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfDir, MAX_PATH);
    wchar_t* slash = wcsrchr(selfDir, L'\\');
    if (slash) *slash = 0;

    std::wstring args = L"-HelperExe \"" + std::wstring(selfDir) + L"\\sde_input_helper.exe\"";
    return RunTaskScript(L"register_task.ps1", args.c_str());
}

int TaskRemove() {
    return RunTaskScript(L"unregister_task.ps1", nullptr);
}

// One-shot evaluation, for troubleshooting "the guard never kicks in".
int RunOnce() {
    const DWORD mode = ReadMode();
    const bool vr = ProcessRunning(L"vrserver.exe");
    const bool dash = ProcessRunning(L"vrdashboard.exe");
    printf("mode=%lu (0=off 1=vrserver 2=vrdashboard)\n", mode);
    printf("vrserver=%d vrdashboard=%d guardActive=%d\n", vr ? 1 : 0, dash ? 1 : 0, GuardActive() ? 1 : 0);
    printf("shouldHold=%d\n", ((mode != 0) && SteamVrRunning(mode)) ? 1 : 0);
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    InitializeCriticalSection(&g_logLock);
    g_logLockReady = true;

    if (argc > 1) {
        if (_wcsicmp(argv[1], L"install") == 0) return InstallService();
        if (_wcsicmp(argv[1], L"uninstall") == 0) return UninstallService();
        if (_wcsicmp(argv[1], L"console") == 0) return RunConsole();
        if (_wcsicmp(argv[1], L"selftest") == 0) return RunSelfTest();
        if (_wcsicmp(argv[1], L"task-install") == 0) return TaskInstall();
        if (_wcsicmp(argv[1], L"task-remove") == 0) return TaskRemove();
        if (_wcsicmp(argv[1], L"once") == 0) return RunOnce();
        printf("Usage: sde_service.exe [install|uninstall|console|selftest|task-install|task-remove|once]\n");
        return 2;
    }

    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(kServiceName), ServiceMain},
        {nullptr, nullptr},
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        printf("StartServiceCtrlDispatcher failed: %lu\n", GetLastError());
        return 1;
    }
    return 0;
}
