// SteamVR Desktop View - elevated input forwarding (client side).
//
// Background: the desktop view modules (vrdesktop.dll and, when the capture path
// is split out, vrdesktop_graphics_capture.dll) inject mouse/keyboard exclusively
// through USER32!SendInput - verified against the SteamVR 2.x import tables, which
// contain no mouse_event/keybd_event/PostMessage at all. vrdashboard.exe runs at
// medium integrity, so UIPI silently drops every event aimed at a window owned by
// an elevated process: the desktop view can see an administrator window but cannot
// click or type into it.
//
// This module installs two import hooks in the desktop view process:
//
//   * USER32!SendInput - events destined for a high-integrity window are forwarded
//     over a named pipe to sde_input_helper.exe, which runs at high integrity in
//     the same interactive session and performs the real SendInput call.
//   * OpenProcess - the desktop view probes the foreground window's process to
//     decide whether it can interact with it. A medium-integrity caller is denied
//     PROCESS_QUERY_INFORMATION for an elevated target, which makes SteamVR give
//     up and display its window switcher; the denied pure-query request is retried
//     with PROCESS_QUERY_LIMITED_INFORMATION, which is granted.
//
// Everything else - normal windows, games, every other SteamVR process - keeps
// using the untouched system functions, so behaviour and latency are unchanged.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#include "input_ipc.h"
#include "proxy_log.h"
#include "version.h"

// Token / SID helpers used by the integrity level probe.
#pragma comment(lib, "advapi32.lib")

namespace {

using PFN_SendInput = UINT(WINAPI*)(UINT, LPINPUT, int);
using PFN_SetThreadDpiAwarenessContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

PFN_SendInput g_origSendInput = nullptr;
// Direct user32!SendInput, resolved once and never cleared. Used as a fallback so
// that Hooked_SendInput can never dereference a null "original" pointer.
PFN_SendInput g_user32SendInput = nullptr;

using PFN_OpenProcess = HANDLE(WINAPI*)(DWORD, BOOL, DWORD);
PFN_OpenProcess g_origOpenProcess = nullptr;
// Same idea as g_user32SendInput: a fallback that is never cleared.
PFN_OpenProcess g_kernel32OpenProcess = nullptr;

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_enabled{false};         // steamvr_desktop_enhance.ini [Input] enable_admin_input
std::atomic<bool> g_helperReady{false};     // pipe connected + handshake accepted
// Number of loaded modules whose USER32!SendInput import slot points at our hook.
// SteamVR ships two interchangeable desktop-view modules and which one is loaded
// varies by build, so every importer is hooked instead of a single fixed name.
std::atomic<int> g_patchedModules{0};

HANDLE g_wakeEvent = nullptr;
HANDLE g_stopEvent = nullptr;
HANDLE g_senderThread = nullptr;

DWORD g_mySession = 0;

// Pending log lines produced under the loader lock; flushed by the sender thread.
std::atomic<uint32_t> g_pendingLogFlags{0};
constexpr uint32_t kLogPatchOk        = 1u << 0;
constexpr uint32_t kLogPatchFailed    = 1u << 1;
constexpr uint32_t kLogUnloaded       = 1u << 2;
constexpr uint32_t kLogFirstCall      = 1u << 3;
constexpr uint32_t kLogQueryDowngrade = 1u << 4;
std::atomic<uint32_t> g_firstCallInputs{0};
std::atomic<bool> g_firstCallSeen{false};
std::atomic<DWORD> g_lastDowngradePid{0};
// Set when vrdesktop.dll is unloaded (desktop view closed) so that anything the
// helper still holds down is released even though the pipe stays connected.
std::atomic<bool> g_releaseAllRequested{false};

// Sticky press state. Once a press is delivered through the helper, the whole
// press/release cycle must stay on the helper: the matching UP event is swallowed
// by UIPI if it is sent natively (e.g. a drag that ends over a normal window),
// which would leave the target application with a permanently held button.
//
// Tracked per key slot (not with a counter): keyboard auto-repeat emits repeated
// DOWN events and exactly one UP, so a counter would never reach zero again and
// would force every later event through the helper forever.
struct PressTracker {
    uint32_t mouseDown = 0;   // bit0 L, bit1 R, bit2 M, bit3 X1, bit4 X2
    bool keyDown[512] = {};   // 0..255 = virtual keys, 256..511 = scan codes
};

PressTracker g_pressed;
SRWLOCK g_pressedLock = SRWLOCK_INIT;

bool HasPendingPress();  // defined next to TrackPressed below

int KeySlotOf(const KEYBDINPUT& ki) {
    if (ki.dwFlags & KEYEVENTF_SCANCODE) return 256 + (ki.wScan & 0xFF);
    if (ki.wVk == 0) return -1;  // VK 0 means "mouse button" inside SendInput
    return ki.wVk & 0xFF;
}

// ---------------------------------------------------------------------------
// Bounded lock-free-ish ring of INPUT events (SRWLOCK is used instead of a plain
// SPSC ring because vrdesktop may inject from more than one thread).
// ---------------------------------------------------------------------------

constexpr uint32_t kRingCapacity = 2048;  // power of two
constexpr uint32_t kRingMask = kRingCapacity - 1;

bool IsPureMove(const INPUT& e);  // defined in the classification helpers below

INPUT g_ring[kRingCapacity];
uint32_t g_ringHead = 0;
uint32_t g_ringTail = 0;
SRWLOCK g_ringLock = SRWLOCK_INIT;

bool RingPush(const INPUT* in, UINT count) {
    if (count == 0) return true;
    AcquireSRWLockExclusive(&g_ringLock);

    bool ok = (g_ringHead - g_ringTail) + count <= kRingCapacity;
    if (!ok) {
        // Queue saturated (helper stalled). Evict the oldest pure moves so that a
        // state-carrying event (button/key DOWN or UP) is never dropped: losing one
        // of those desynchronises the press state on both sides.
        while ((g_ringHead - g_ringTail) + count > kRingCapacity && g_ringTail != g_ringHead &&
               IsPureMove(g_ring[g_ringTail & kRingMask])) {
            ++g_ringTail;
        }
        ok = (g_ringHead - g_ringTail) + count <= kRingCapacity;
    }

    if (ok) {
        for (UINT i = 0; i < count; ++i) {
            g_ring[(g_ringHead + i) & kRingMask] = in[i];
        }
        g_ringHead += count;
    }
    ReleaseSRWLockExclusive(&g_ringLock);
    return ok;
}

UINT RingPop(INPUT* out, UINT maxCount) {
    AcquireSRWLockExclusive(&g_ringLock);
    UINT available = g_ringHead - g_ringTail;
    UINT n = available < maxCount ? available : maxCount;
    for (UINT i = 0; i < n; ++i) {
        out[i] = g_ring[(g_ringTail + i) & kRingMask];
    }
    g_ringTail += n;
    ReleaseSRWLockExclusive(&g_ringLock);
    return n;
}

void RingClear() {
    AcquireSRWLockExclusive(&g_ringLock);
    g_ringTail = g_ringHead;
    ReleaseSRWLockExclusive(&g_ringLock);
}

// ---------------------------------------------------------------------------
// Integrity level probe with a tiny cache (the hook runs at pointer/move rate).
// ---------------------------------------------------------------------------

struct IntegrityCacheEntry {
    DWORD pid;
    ULONGLONG expireTick;
    bool high;
};

constexpr int kIntegrityCacheSize = 32;
IntegrityCacheEntry g_integrityCache[kIntegrityCacheSize];
int g_integrityCacheCursor = 0;
SRWLOCK g_integrityLock = SRWLOCK_INIT;

bool QueryProcessHighIntegrity(DWORD pid) {
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) {
        // Protected processes (and processes of other users we may not touch)
        // deny even PROCESS_QUERY_LIMITED_INFORMATION. Treat as elevated: worst
        // case we forward an event that would have worked natively anyway.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    bool high = false;
    HANDLE token = nullptr;
    if (OpenProcessToken(proc, TOKEN_QUERY, &token)) {
        BYTE buffer[256] = {};
        DWORD needed = 0;
        if (GetTokenInformation(token, TokenIntegrityLevel, buffer, sizeof(buffer), &needed)) {
            auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer);
            if (label->Label.Sid) {
                UCHAR* count = GetSidSubAuthorityCount(label->Label.Sid);
                if (count && *count > 0) {
                    DWORD rid = *GetSidSubAuthority(label->Label.Sid, *count - 1);
                    high = rid >= SECURITY_MANDATORY_HIGH_RID;
                }
            }
        }
        CloseHandle(token);
    }
    CloseHandle(proc);
    return high;
}

bool IsHighIntegrityPid(DWORD pid) {
    if (pid == 0) return false;
    const ULONGLONG now = GetTickCount64();

    AcquireSRWLockShared(&g_integrityLock);
    for (int i = 0; i < kIntegrityCacheSize; ++i) {
        if (g_integrityCache[i].pid == pid && g_integrityCache[i].expireTick > now) {
            const bool cached = g_integrityCache[i].high;
            ReleaseSRWLockShared(&g_integrityLock);
            return cached;
        }
    }
    ReleaseSRWLockShared(&g_integrityLock);

    const bool high = QueryProcessHighIntegrity(pid);

    AcquireSRWLockExclusive(&g_integrityLock);
    IntegrityCacheEntry& slot = g_integrityCache[g_integrityCacheCursor];
    g_integrityCacheCursor = (g_integrityCacheCursor + 1) % kIntegrityCacheSize;
    slot.pid = pid;
    slot.expireTick = now + 500;
    slot.high = high;
    ReleaseSRWLockExclusive(&g_integrityLock);
    return high;
}

bool IsWindowHighIntegrity(HWND hwnd) {
    if (!hwnd) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return IsHighIntegrityPid(pid);
}

// ---------------------------------------------------------------------------
// Input classification helpers
// ---------------------------------------------------------------------------

constexpr DWORD kMouseNonMoveFlags =
    MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP | MOUSEEVENTF_RIGHTDOWN | MOUSEEVENTF_RIGHTUP |
    MOUSEEVENTF_MIDDLEDOWN | MOUSEEVENTF_MIDDLEUP | MOUSEEVENTF_XDOWN | MOUSEEVENTF_XUP |
    MOUSEEVENTF_WHEEL | MOUSEEVENTF_HWHEEL;

bool IsPureMove(const INPUT& e) {
    if (e.type != INPUT_MOUSE) return false;
    if ((e.mi.dwFlags & MOUSEEVENTF_MOVE) == 0) return false;
    return (e.mi.dwFlags & kMouseNonMoveFlags) == 0;
}

bool BatchIsPureMoves(const INPUT* in, UINT count) {
    for (UINT i = 0; i < count; ++i) {
        if (!IsPureMove(in[i])) return false;
    }
    return count > 0;
}

// Resolves whether the window the mouse event will land on belongs to a
// high-integrity process.
//
// vrdashboard.exe has no dpiAware manifest entry (verified), i.e. it is DPI
// unaware, so the thread DPI context is raised to PMv2 for the *whole*
// computation: the absolute coordinates must be converted against physical
// screen metrics AND WindowFromPoint must receive them as physical coordinates.
// Restoring the context before WindowFromPoint made the system treat the
// physical point as a logical one and mis-hit by the scaling factor.
bool IsMouseTargetHighIntegrity(const INPUT& e) {
    static PFN_SetThreadDpiAwarenessContext pSetThreadDpi = []() -> PFN_SetThreadDpiAwarenessContext {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32 ? reinterpret_cast<PFN_SetThreadDpiAwarenessContext>(
                            GetProcAddress(user32, "SetThreadDpiAwarenessContext"))
                      : nullptr;
    }();

    DPI_AWARENESS_CONTEXT previous = nullptr;
    if (pSetThreadDpi) previous = pSetThreadDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    POINT pt{};
    bool resolved = false;
    if (e.mi.dwFlags & MOUSEEVENTF_ABSOLUTE) {
        int width = 0, height = 0, originX = 0, originY = 0;
        if (e.mi.dwFlags & MOUSEEVENTF_VIRTUALDESK) {
            originX = GetSystemMetrics(SM_XVIRTUALSCREEN);
            originY = GetSystemMetrics(SM_YVIRTUALSCREEN);
            width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        } else {
            width = GetSystemMetrics(SM_CXSCREEN);
            height = GetSystemMetrics(SM_CYSCREEN);
        }
        if (width > 0 && height > 0) {
            pt.x = originX + MulDiv(e.mi.dx, width, 65535);
            pt.y = originY + MulDiv(e.mi.dy, height, 65535);
            if (pt.x >= originX + width) pt.x = originX + width - 1;
            if (pt.y >= originY + height) pt.y = originY + height - 1;
            resolved = true;
        }
    } else {
        resolved = GetCursorPos(&pt) != FALSE;
    }

    bool high = false;
    if (resolved) {
        HWND hwnd = WindowFromPoint(pt);
        if (hwnd) high = IsWindowHighIntegrity(hwnd);
    }

    if (pSetThreadDpi && previous) pSetThreadDpi(previous);
    return high;
}

// Decides whether this batch must travel through the helper.
// Cheap path first: a press cycle already owned by the helper is sticky, and the
// foreground window covers keyboard events plus clicks that will raise a window.
// Only real (non-move) mouse events pay for WindowFromPoint, because the window
// under the cursor can be elevated even when the foreground window is not.
bool ShouldForward(const INPUT* in, UINT count) {
#ifdef SHRV_TEST_FORCE_FORWARD
    // Test builds only (never shipped): forward unconditionally so the whole
    // hook -> queue -> pipe -> helper path can be exercised without an elevated
    // window in the foreground.
    (void)in; (void)count;
    return true;
#endif

    if (HasPendingPress()) return true;

    if (IsWindowHighIntegrity(GetForegroundWindow())) return true;

    for (UINT i = 0; i < count; ++i) {
        const INPUT& e = in[i];
        if (e.type != INPUT_MOUSE) continue;
        if (IsPureMove(e)) continue;
        if (IsMouseTargetHighIntegrity(e)) return true;
    }
    return false;
}

void TrackPressed(const INPUT* in, UINT count) {
    AcquireSRWLockExclusive(&g_pressedLock);
    for (UINT i = 0; i < count; ++i) {
        const INPUT& e = in[i];
        if (e.type == INPUT_MOUSE) {
            const DWORD f = e.mi.dwFlags;
            if (f & MOUSEEVENTF_LEFTDOWN) g_pressed.mouseDown |= 0x01;
            if (f & MOUSEEVENTF_LEFTUP) g_pressed.mouseDown &= ~0x01u;
            if (f & MOUSEEVENTF_RIGHTDOWN) g_pressed.mouseDown |= 0x02;
            if (f & MOUSEEVENTF_RIGHTUP) g_pressed.mouseDown &= ~0x02u;
            if (f & MOUSEEVENTF_MIDDLEDOWN) g_pressed.mouseDown |= 0x04;
            if (f & MOUSEEVENTF_MIDDLEUP) g_pressed.mouseDown &= ~0x04u;
            if (f & MOUSEEVENTF_XDOWN) {
                const DWORD button = e.mi.mouseData & 0xFFFF;
                g_pressed.mouseDown |= (button == XBUTTON2) ? 0x10u : 0x08u;
            }
            if (f & MOUSEEVENTF_XUP) {
                const DWORD button = e.mi.mouseData & 0xFFFF;
                g_pressed.mouseDown &= ~((button == XBUTTON2) ? 0x10u : 0x08u);
            }
        } else if (e.type == INPUT_KEYBOARD) {
            const int slot = KeySlotOf(e.ki);
            if (slot >= 0) g_pressed.keyDown[slot] = (e.ki.dwFlags & KEYEVENTF_KEYUP) == 0;
        }
    }
    ReleaseSRWLockExclusive(&g_pressedLock);
}

bool HasPendingPress() {
    bool pending = false;
    AcquireSRWLockShared(&g_pressedLock);
    if (g_pressed.mouseDown != 0) {
        pending = true;
    } else {
        for (int i = 0; i < 512; ++i) {
            if (g_pressed.keyDown[i]) { pending = true; break; }
        }
    }
    ReleaseSRWLockShared(&g_pressedLock);
    return pending;
}

void ResetPressedState() {
    AcquireSRWLockExclusive(&g_pressedLock);
    ZeroMemory(&g_pressed, sizeof(g_pressed));
    ReleaseSRWLockExclusive(&g_pressedLock);
}

// ---------------------------------------------------------------------------
// IAT patching
// ---------------------------------------------------------------------------

bool PatchImportSlot(HMODULE module, const char* importDll, const char* function,
                     void* hook, void** original) {
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<BYTE*>(module) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const IMAGE_DATA_DIRECTORY& dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        reinterpret_cast<BYTE*>(module) + dir.VirtualAddress);

    for (; desc->Name != 0; ++desc) {
        const char* dllName = reinterpret_cast<const char*>(
            reinterpret_cast<BYTE*>(module) + desc->Name);
        if (_stricmp(dllName, importDll) != 0) continue;

        const DWORD nameRva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        auto* lookup = reinterpret_cast<IMAGE_THUNK_DATA*>(
            reinterpret_cast<BYTE*>(module) + nameRva);
        auto* slot = reinterpret_cast<IMAGE_THUNK_DATA*>(
            reinterpret_cast<BYTE*>(module) + desc->FirstThunk);

        for (; lookup->u1.AddressOfData != 0; ++lookup, ++slot) {
            if (IMAGE_SNAP_BY_ORDINAL(lookup->u1.Ordinal)) continue;
            auto* name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                reinterpret_cast<BYTE*>(module) + lookup->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(name->Name), function) != 0) continue;

            // Idempotent: the loader notification and the polling fallback can race,
            // and re-patching would record our own hook as the "original" function
            // and recurse into ourselves forever.
            if (slot->u1.Function == reinterpret_cast<ULONG_PTR>(hook)) return true;

            DWORD oldProtect = 0;
            if (!VirtualProtect(&slot->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
                return false;
            }
            if (original) *original = reinterpret_cast<void*>(slot->u1.Function);
            slot->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            DWORD ignored = 0;
            VirtualProtect(&slot->u1.Function, sizeof(void*), oldProtect, &ignored);
            return true;
        }
        return false;
    }
    return false;
}

UINT WINAPI Hooked_SendInput(UINT cInputs, LPINPUT pInputs, int cbSize);
HANDLE WINAPI Hooked_OpenProcess(DWORD access, BOOL inherit, DWORD pid);

// Same as PatchImportSlot, but matches the function name in every import
// descriptor of the module. Needed for OpenProcess, which different modules
// import from kernel32.dll, kernelbase.dll or an api-ms-win-core-* API set
// depending on how they were built.
bool PatchImportSlotAnyDll(HMODULE module, const char* function,
                           void* hook, void** original) {
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<BYTE*>(module) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const IMAGE_DATA_DIRECTORY& dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        reinterpret_cast<BYTE*>(module) + dir.VirtualAddress);

    bool any = false;
    for (; desc->Name != 0; ++desc) {
        const DWORD nameRva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        auto* lookup = reinterpret_cast<IMAGE_THUNK_DATA*>(
            reinterpret_cast<BYTE*>(module) + nameRva);
        auto* slot = reinterpret_cast<IMAGE_THUNK_DATA*>(
            reinterpret_cast<BYTE*>(module) + desc->FirstThunk);

        for (; lookup->u1.AddressOfData != 0; ++lookup, ++slot) {
            if (IMAGE_SNAP_BY_ORDINAL(lookup->u1.Ordinal)) continue;
            auto* name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                reinterpret_cast<BYTE*>(module) + lookup->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(name->Name), function) != 0) continue;
            if (slot->u1.Function == reinterpret_cast<ULONG_PTR>(hook)) continue;

            DWORD oldProtect = 0;
            if (!VirtualProtect(&slot->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
                continue;
            }
            if (original && !*original) *original = reinterpret_cast<void*>(slot->u1.Function);
            slot->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            DWORD ignored = 0;
            VirtualProtect(&slot->u1.Function, sizeof(void*), oldProtect, &ignored);
            any = true;
        }
    }
    return any;
}

// SteamVR ships two interchangeable desktop-view modules: vrdesktop.dll, and
// vrdesktop_graphics_capture.dll when the capture path is split out. Both import
// USER32!SendInput and both carry the same "SendInput failed" string, so pinning
// the hook to one hard-coded module name silently misses the other - the pipe and
// the helper look healthy while nothing is ever intercepted. Hook every importer.
//
// kernel32!OpenProcess is itself a stub that jumps through KERNEL32's own import
// table. Patching that slot makes the "original" pointer resolve back to the hook
// and recurse until the stack is gone, so the modules that provide or forward the
// API are skipped. Only application modules (the desktop view, its dependencies
// and this proxy) are patched, which is where the queries come from anyway.
bool IsSystemProviderName(const wchar_t* name, size_t length) {
    if (!name || length == 0) return false;
    auto equals = [&](const wchar_t* candidate) {
        const size_t len = wcslen(candidate);
        if (len != length) return false;
        return _wcsnicmp(name, candidate, len) == 0;
    };
    if (equals(L"kernel32.dll")) return true;
    if (equals(L"kernelbase.dll")) return true;
    if (equals(L"ntdll.dll")) return true;
    static const wchar_t kApiSetPrefix[] = L"api-ms-win-";
    constexpr size_t kApiSetPrefixLen = (sizeof(kApiSetPrefix) / sizeof(wchar_t)) - 1;
    if (length > kApiSetPrefixLen && _wcsnicmp(name, kApiSetPrefix, kApiSetPrefixLen) == 0) {
        return true;
    }
    return false;
}

// Called with the loader lock held (DLL notification): no logging, no allocation,
// no LoadLibrary, no thread creation in here.
bool PatchModuleLocked(HMODULE module, const wchar_t* baseName, size_t baseNameLength) {
    if (!module) return false;
    bool any = false;
    if (PatchImportSlot(module, "USER32.dll", "SendInput",
                        reinterpret_cast<void*>(&Hooked_SendInput),
                        reinterpret_cast<void**>(&g_origSendInput))) {
        any = true;
    }
    if (!IsSystemProviderName(baseName, baseNameLength) &&
        PatchImportSlotAnyDll(module, "OpenProcess",
                              reinterpret_cast<void*>(&Hooked_OpenProcess),
                              reinterpret_cast<void**>(&g_origOpenProcess))) {
        any = true;
    }
    return any;
}

using PFN_EnumProcessModules = BOOL(WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD);
using PFN_GetModuleBaseNameW = DWORD(WINAPI*)(HANDLE, HMODULE, LPWSTR, DWORD);

// Full sweep of the current module list. Runs on the sender thread (never inside
// the loader lock), so it may allocate and build the log string.
int PatchAllLoadedModules(std::wstring* patchedNames) {
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!kernel32) return 0;
    auto enumFn = reinterpret_cast<PFN_EnumProcessModules>(
        GetProcAddress(kernel32, "K32EnumProcessModules"));
    auto nameFn = reinterpret_cast<PFN_GetModuleBaseNameW>(
        GetProcAddress(kernel32, "K32GetModuleBaseNameW"));
    if (!enumFn) return 0;

    HMODULE modules[768] = {};
    DWORD needed = 0;
    if (!enumFn(GetCurrentProcess(), modules, sizeof(modules), &needed)) return 0;

    const DWORD count = needed / sizeof(HMODULE);
    int patched = 0;
    for (DWORD i = 0; i < count && i < 768; ++i) {
        wchar_t name[MAX_PATH] = {};
        DWORD nameLen = 0;
        if (nameFn) nameLen = nameFn(GetCurrentProcess(), modules[i], name, MAX_PATH);
        if (!PatchModuleLocked(modules[i], name, nameLen)) continue;
        ++patched;
        if (patchedNames && nameLen > 0) {
            if (!patchedNames->empty()) *patchedNames += L", ";
            *patchedNames += name;
        }
    }
    return patched;
}

// LdrRegisterDllNotification (ntdll, stable since Windows 7). The NT structures
// are declared locally so that winternl.h does not have to be pulled in.
struct NtUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct LdrDllNotificationData {
    ULONG Flags;
    const NtUnicodeString* FullDllName;
    const NtUnicodeString* BaseDllName;
    PVOID DllBase;
    PVOID SizeOfImage;
    PVOID Reserved3;
    PVOID Reserved4;
    PVOID Reserved5;
    PVOID Reserved6;
};

using PFN_LdrRegisterDllNotification = LONG(NTAPI*)(ULONG, PVOID, PVOID, PVOID*);

constexpr ULONG kDllNotificationReasonLoaded = 1;
constexpr ULONG kDllNotificationReasonUnloaded = 2;

VOID NTAPI OnDllNotification(ULONG reason, const LdrDllNotificationData* data, PVOID) {
    if (!data) return;
    HMODULE module = reinterpret_cast<HMODULE>(data->DllBase);
    if (!module) return;

    if (reason == kDllNotificationReasonLoaded) {
        // Try every newly loaded module, not just the desktop-view one: the hook is
        // a no-op for modules that import neither USER32!SendInput nor OpenProcess.
        const wchar_t* base = nullptr;
        size_t baseLen = 0;
        if (data->BaseDllName && data->BaseDllName->Buffer) {
            base = data->BaseDllName->Buffer;
            baseLen = data->BaseDllName->Length / sizeof(wchar_t);
        }
        if (PatchModuleLocked(module, base, baseLen)) {
            g_patchedModules.fetch_add(1, std::memory_order_relaxed);
            g_pendingLogFlags.fetch_or(kLogPatchOk);
        }
    } else if (reason == kDllNotificationReasonUnloaded) {
        // The module carrying the hook may be gone and a replacement may already be
        // loaded, so force a full sweep on the next housekeeping tick.
        g_patchedModules.store(0, std::memory_order_release);
        g_releaseAllRequested.store(true, std::memory_order_relaxed);
        g_pendingLogFlags.fetch_or(kLogUnloaded);
        SetEvent(g_wakeEvent);
    }
}

void RegisterDllNotification() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    auto registerFn = reinterpret_cast<PFN_LdrRegisterDllNotification>(
        GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    if (!registerFn) {
        ProxyLog("Input forward: LdrRegisterDllNotification unavailable, relying on polling");
        return;
    }
    PVOID cookie = nullptr;
    LONG status = registerFn(0, reinterpret_cast<PVOID>(&OnDllNotification), nullptr, &cookie);
    if (status < 0) {
        ProxyLog("Input forward: LdrRegisterDllNotification failed (0x%08x), relying on polling", status);
    }
}

// ---------------------------------------------------------------------------
// Pipe transport
// ---------------------------------------------------------------------------

bool SameUserToken(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return false;

    BYTE mine[256] = {}, theirs[256] = {};
    DWORD mineLen = 0, theirsLen = 0;
    bool same = false;
    HANDLE self = GetCurrentProcess();
    if (GetTokenInformation(token, TokenUser, theirs, sizeof(theirs), &theirsLen)) {
        HANDLE selfToken = nullptr;
        if (OpenProcessToken(self, TOKEN_QUERY, &selfToken)) {
            if (GetTokenInformation(selfToken, TokenUser, mine, sizeof(mine), &mineLen)) {
                same = EqualSid(reinterpret_cast<TOKEN_USER*>(mine)->User.Sid,
                                reinterpret_cast<TOKEN_USER*>(theirs)->User.Sid) != FALSE;
            }
            CloseHandle(selfToken);
        }
    }
    CloseHandle(token);
    return same;
}

// Rejects a pipe server that is not the helper we installed. A same-user process
// could otherwise squat the pipe name and harvest every keystroke typed into the
// desktop view.
bool VerifyPipeServer(HANDLE pipe) {
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pid)) return false;

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;

    bool ok = SameUserToken(proc);

    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    if (ok && QueryFullProcessImageNameW(proc, 0, path, &size)) {
        const wchar_t* slash = wcsrchr(path, L'\\');
        const wchar_t* fileName = slash ? slash + 1 : path;
        ok = _wcsicmp(fileName, L"sde_input_helper.exe") == 0;

#ifndef SHRV_TEST_FORCE_FORWARD
        if (ok) {
            wchar_t programFiles[MAX_PATH] = {};
            if (GetEnvironmentVariableW(L"ProgramFiles", programFiles, MAX_PATH) > 0) {
                const size_t len = wcslen(programFiles);
                ok = _wcsnicmp(path, programFiles, len) == 0 && (path[len] == L'\\' || path[len] == L'/');
            }
        }
#endif
    } else {
        ok = false;
    }

    CloseHandle(proc);
    return ok;
}

bool OverlappedWrite(HANDLE pipe, HANDLE event, const void* data, DWORD bytes, DWORD timeoutMs) {
    OVERLAPPED ov{};
    ov.hEvent = event;
    ResetEvent(event);
    DWORD written = 0;
    if (!WriteFile(pipe, data, bytes, &written, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(event, timeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &ov);
            // Must wait for the cancellation to land before `ov` (stack) goes away,
            // otherwise the kernel can write the completion status into dead stack.
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            return false;
        }
        if (!GetOverlappedResult(pipe, &ov, &written, FALSE)) return false;
    }
    return written == bytes;
}

bool OverlappedRead(HANDLE pipe, HANDLE event, void* data, DWORD bytes, DWORD* readOut, DWORD timeoutMs) {
    OVERLAPPED ov{};
    ov.hEvent = event;
    ResetEvent(event);
    DWORD read = 0;
    if (!ReadFile(pipe, data, bytes, &read, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(event, timeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            return false;
        }
        if (!GetOverlappedResult(pipe, &ov, &read, FALSE)) return false;
    }
    if (readOut) *readOut = read;
    return true;
}

void TryStartHelperTask() {
    wchar_t systemDir[MAX_PATH] = {};
    if (!GetSystemDirectoryW(systemDir, MAX_PATH)) return;
    std::wstring exe = std::wstring(systemDir) + L"\\schtasks.exe";

    wchar_t cmdLine[] = L"schtasks.exe /run /tn \"SteamVRDesktopEnhanceInput\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), cmdLine, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ProxyLog("Input forward: requested helper start via Task Scheduler");
    }
}

HANDLE ConnectToHelper(HANDLE event) {
    wchar_t pipeName[128] = {};
    ShrvInput::BuildPipeName(pipeName, _countof(pipeName), g_mySession);

    HANDLE pipe = CreateFileW(pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    if (!VerifyPipeServer(pipe)) {
        ProxyLog("Input forward: rejected pipe server (not our helper), closing");
        CloseHandle(pipe);
        return INVALID_HANDLE_VALUE;
    }

    BYTE request[sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::HandshakeReq)] = {};
    auto* header = reinterpret_cast<ShrvInput::MsgHeader*>(request);
    header->magic = ShrvInput::kMagic;
    header->type = static_cast<uint16_t>(ShrvInput::MsgType::HandshakeReq);
    header->payloadBytes = sizeof(ShrvInput::HandshakeReq);

    auto* hello = reinterpret_cast<ShrvInput::HandshakeReq*>(request + sizeof(ShrvInput::MsgHeader));
    hello->protocolVersion = ShrvInput::kProtocolVersion;
    hello->clientPid = GetCurrentProcessId();
    hello->clientSession = g_mySession;
    hello->inputStructSize = static_cast<uint32_t>(sizeof(INPUT));

    if (!OverlappedWrite(pipe, event, request, sizeof(request), 2000)) {
        CloseHandle(pipe);
        return INVALID_HANDLE_VALUE;
    }

    BYTE response[sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::HandshakeResp)] = {};
    DWORD read = 0;
    if (!OverlappedRead(pipe, event, response, sizeof(response), &read, 5000) ||
        read < sizeof(response)) {
        CloseHandle(pipe);
        return INVALID_HANDLE_VALUE;
    }

    auto* replyHeader = reinterpret_cast<ShrvInput::MsgHeader*>(response);
    auto* reply = reinterpret_cast<ShrvInput::HandshakeResp*>(response + sizeof(ShrvInput::MsgHeader));
    if (replyHeader->magic != ShrvInput::kMagic ||
        replyHeader->type != static_cast<uint16_t>(ShrvInput::MsgType::HandshakeResp) ||
        reply->protocolVersion != ShrvInput::kProtocolVersion ||
        reply->status != ShrvInput::kStatusOk) {
        ProxyLog("Input forward: helper handshake rejected (status=%u, protocol=%u)",
                 reply->status, reply->protocolVersion);
        CloseHandle(pipe);
        return INVALID_HANDLE_VALUE;
    }

    ProxyLog("Input forward: connected to helper (pid=%lu, protocol=%u)",
             reply->serverPid, reply->protocolVersion);
    return pipe;
}

bool SendBatch(HANDLE pipe, HANDLE event, const INPUT* inputs, UINT count) {
    BYTE buffer[sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader) +
                ShrvInput::kMaxInputsPerPacket * sizeof(INPUT)] = {};
    auto* header = reinterpret_cast<ShrvInput::MsgHeader*>(buffer);
    header->magic = ShrvInput::kMagic;
    header->type = static_cast<uint16_t>(ShrvInput::MsgType::InputBatch);
    header->payloadBytes = static_cast<uint16_t>(sizeof(ShrvInput::InputBatchHeader) + count * sizeof(INPUT));

    auto* batch = reinterpret_cast<ShrvInput::InputBatchHeader*>(buffer + sizeof(ShrvInput::MsgHeader));
    batch->count = count;
    batch->inputStructSize = static_cast<uint32_t>(sizeof(INPUT));

    memcpy(buffer + sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader),
           inputs, count * sizeof(INPUT));

    const DWORD bytes = sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader) +
                        count * sizeof(INPUT);
    return OverlappedWrite(pipe, event, buffer, bytes, 1000);
}

bool SendReleaseAll(HANDLE pipe, HANDLE event) {
    BYTE buffer[sizeof(ShrvInput::MsgHeader)] = {};
    auto* header = reinterpret_cast<ShrvInput::MsgHeader*>(buffer);
    header->magic = ShrvInput::kMagic;
    header->type = static_cast<uint16_t>(ShrvInput::MsgType::ReleaseAll);
    header->payloadBytes = 0;
    return OverlappedWrite(pipe, event, buffer, sizeof(buffer), 1000);
}

// Collapses runs of consecutive pure mouse moves down to the last one. Keeps the
// packet rate low without ever reordering or dropping a button/wheel event.
UINT MergeMoves(const INPUT* in, UINT count, INPUT* out) {
    UINT written = 0;
    for (UINT i = 0; i < count; ++i) {
        if (IsPureMove(in[i]) && i + 1 < count && IsPureMove(in[i + 1])) continue;
        out[written++] = in[i];
    }
    return written;
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

std::wstring ConfigPath() {
    wchar_t path[MAX_PATH] = {};
    if (!g_selfModule || !GetModuleFileNameW(g_selfModule, path, MAX_PATH)) return L"";
    std::wstring s(path);
    const size_t pos = s.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return s.substr(0, pos) + L"\\steamvr_desktop_enhance.ini";
}

void ReloadConfig(bool logChange) {
    const std::wstring path = ConfigPath();
    if (path.empty()) return;
    const bool enabled = GetPrivateProfileIntW(L"Input", L"enable_admin_input", 0, path.c_str()) != 0;
    if (enabled != g_enabled.load(std::memory_order_relaxed)) {
        g_enabled.store(enabled, std::memory_order_relaxed);
        if (logChange) {
            ProxyLog("Input forward: elevated admin-window input %s via config",
                     enabled ? "ENABLED" : "DISABLED");
        }
    }
}

// ---------------------------------------------------------------------------
// Sender thread
// ---------------------------------------------------------------------------

void FlushPendingLogs() {
    const uint32_t flags = g_pendingLogFlags.exchange(0);
    if (flags & kLogPatchOk) {
        ProxyLog("SendInput IAT hooked in %d module(s) - hook is live",
                 g_patchedModules.load(std::memory_order_relaxed));
    }
    if (flags & kLogUnloaded) ProxyLog("desktop view module unloaded, hook re-armed");
    if (flags & kLogFirstCall) {
        ProxyLog("Hooked_SendInput: first intercepted call (cInputs=%u) - hook is live",
                 g_firstCallInputs.load(std::memory_order_relaxed));
    }
    if (flags & kLogQueryDowngrade) {
        ProxyLog("OpenProcess: retried with PROCESS_QUERY_LIMITED_INFORMATION for elevated pid=%lu "
                 "(desktop view keeps the window usable)",
                 g_lastDowngradePid.load(std::memory_order_relaxed));
    }
}

DWORD WINAPI SenderThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) return 0;

    HANDLE pipe = INVALID_HANDLE_VALUE;
    ULONGLONG lastStartAttempt = 0;
    DWORD startBackoffMs = 30000;
    ULONGLONG lastHousekeeping = 0;
    ULONGLONG lastConfigCheck = 0;
    ULONGLONG lastConfigWrite = 0;
    const ULONGLONG startedAt = GetTickCount64();
    bool warnedNoHelper = false;
    bool diagnosedNoImporter = false;

    for (;;) {
        if (WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0) break;

        const ULONGLONG now = GetTickCount64();

        // Cheap (an atomic exchange when there is nothing pending) and keeps the
        // diagnostics timely even if the hook was installed mid-session.
        FlushPendingLogs();

        if (now - lastHousekeeping >= 2000) {
            lastHousekeeping = now;
            if (g_patchedModules.load(std::memory_order_acquire) == 0) {
                std::wstring names;
                const int patched = PatchAllLoadedModules(&names);
                if (patched > 0) {
                    g_patchedModules.store(patched, std::memory_order_release);
                    ProxyLog("SendInput IAT hooked in %d module(s): %ls", patched, names.c_str());
                } else if (!diagnosedNoImporter && now - startedAt >= 6000) {
                    // Never fail silently again: if nothing has been hooked a few
                    // seconds in, say so instead of looking healthy in the logs.
                    diagnosedNoImporter = true;
                    ProxyLog("Input forward: no module in this process imports USER32!SendInput yet; "
                             "waiting for the SteamVR desktop-view module to load");
                }
            }
        }

        if (now - lastConfigCheck >= 1500) {
            lastConfigCheck = now;
            uint64_t writeTime = 0;
            const std::wstring path = ConfigPath();
            if (!path.empty()) {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
                    writeTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                                fad.ftLastWriteTime.dwLowDateTime;
                }
            }
            if (writeTime != lastConfigWrite) {
                lastConfigWrite = writeTime;
                ReloadConfig(true);
            }
        }

        if (pipe == INVALID_HANDLE_VALUE) {
            if (!g_enabled.load(std::memory_order_relaxed)) {
                // Feature switched off: keep the proxy completely idle.
                WaitForSingleObject(g_stopEvent, 500);
                continue;
            }

            pipe = ConnectToHelper(event);
            if (pipe == INVALID_HANDLE_VALUE) {
                g_helperReady.store(false, std::memory_order_relaxed);
                RingClear();
                ResetPressedState();
                if (g_enabled.load(std::memory_order_relaxed)) {
                    if (!warnedNoHelper) {
                        warnedNoHelper = true;
                        ProxyLog("Input forward: helper not reachable, elevated windows stay unclickable. "
                                 "Re-run the installer, or sign out/in if the helper was killed manually "
                                 "(a standard user cannot start the scheduled task on demand)");
                    }
                    if (now - lastStartAttempt >= startBackoffMs) {
                        lastStartAttempt = now;
                        // Back off up to 5 minutes so a permanently absent helper
                        // does not spawn a process every 30 seconds.
                        if (startBackoffMs < 300000) startBackoffMs *= 2;
                        TryStartHelperTask();
                    }
                }
                WaitForSingleObject(g_stopEvent, 1000);
                continue;
            }
            g_helperReady.store(true, std::memory_order_relaxed);
            warnedNoHelper = false;
            startBackoffMs = 30000;
        }

        if (!g_enabled.load(std::memory_order_relaxed)) {
            // Disabled at runtime: drop the connection so the helper goes idle.
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            g_helperReady.store(false, std::memory_order_relaxed);
            RingClear();
            ResetPressedState();
            continue;
        }

        if (g_releaseAllRequested.exchange(false, std::memory_order_relaxed)) {
            SendReleaseAll(pipe, event);
        }

        INPUT batch[ShrvInput::kMaxInputsPerPacket];
        const UINT popped = RingPop(batch, ShrvInput::kMaxInputsPerPacket);
        if (popped == 0) {
            // Nothing queued: sleep until the producer pokes us (or 200 ms, which
            // bounds the reaction time to a config/helper state change).
            WaitForSingleObject(g_wakeEvent, 200);
            continue;
        }

        INPUT merged[ShrvInput::kMaxInputsPerPacket];
        const UINT mergedCount = MergeMoves(batch, popped, merged);
        if (mergedCount == 0) continue;

        if (!SendBatch(pipe, event, merged, mergedCount)) {
            ProxyLog("Input forward: helper pipe broken, falling back to native SendInput");
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            g_helperReady.store(false, std::memory_order_relaxed);
            RingClear();
            ResetPressedState();
        }
    }

    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    CloseHandle(event);
    return 0;
}

// ---------------------------------------------------------------------------
// Hook: OpenProcess
// ---------------------------------------------------------------------------

// The desktop view decides whether it can interact with the foreground window by
// opening that window's process. It asks for PROCESS_QUERY_INFORMATION (with
// PROCESS_VM_READ in some builds), which Windows denies with ERROR_ACCESS_DENIED
// as soon as the target runs at a higher integrity level. SteamVR then logs
//
//     Will not cache name for PID: <pid>, reason: 5
//     Unable to interact with foreground window. Displaying window switcher.
//
// and throws the user into its own window list the moment an elevated window is
// clicked - which is exactly the interaction this feature is supposed to provide.
//
// PROCESS_QUERY_LIMITED_INFORMATION is granted in that situation and is enough
// for everything the desktop view does with the handle: QueryFullProcessImageName
// and GetModuleFileNameEx both return the full image path, and OpenProcessToken +
// GetTokenInformation still report the integrity level (all verified against an
// elevated process from a medium-integrity one). So a denied pure-query request is
// retried with the limited mask.
//
// Anything that grants write-like power over the target is never downgraded: a
// caller asking for VM_WRITE or DUP_HANDLE must keep failing rather than silently
// receive a weaker handle.
// True when the bridge can actually deliver input. Until the helper has answered
// the handshake there is nothing to gain from making the desktop view believe an
// elevated window is usable: it would drop its window-switcher fallback while
// input still could not be delivered.
bool BridgeActive() {
#ifdef SHRV_TEST_FORCE_ENABLE
    // Test builds only (never shipped): exercise the hooks without a helper.
    return true;
#else
    return g_enabled.load(std::memory_order_relaxed) &&
           g_helperReady.load(std::memory_order_relaxed);
#endif
}

HANDLE WINAPI Hooked_OpenProcess(DWORD access, BOOL inherit, DWORD pid) {
    PFN_OpenProcess original = g_origOpenProcess ? g_origOpenProcess : g_kernel32OpenProcess;
    if (!original) return nullptr;

    HANDLE handle = original(access, inherit, pid);
    if (handle) return handle;
    if (GetLastError() != ERROR_ACCESS_DENIED) return handle;

    if (!BridgeActive()) return handle;

    constexpr DWORD kPrivileged = PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                                  PROCESS_CREATE_THREAD | PROCESS_DUP_HANDLE |
                                  PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME |
                                  PROCESS_SET_INFORMATION | PROCESS_SET_QUOTA |
                                  PROCESS_CREATE_PROCESS;
    if (access & kPrivileged) return handle;
    if ((access & (PROCESS_QUERY_INFORMATION | PROCESS_VM_READ)) == 0) return handle;

    HANDLE retry = original(PROCESS_QUERY_LIMITED_INFORMATION, inherit, pid);
    if (retry) {
        // OpenProcess leaves the last error at zero on success; the failed attempt
        // above would otherwise leave ERROR_ACCESS_DENIED behind for the caller.
        SetLastError(ERROR_SUCCESS);
        g_lastDowngradePid.store(pid, std::memory_order_relaxed);
        g_pendingLogFlags.fetch_or(kLogQueryDowngrade);
    }
    return retry;
}

// ---------------------------------------------------------------------------
// Hook: SendInput
// ---------------------------------------------------------------------------

UINT WINAPI Hooked_SendInput(UINT cInputs, LPINPUT pInputs, int cbSize) {
    PFN_SendInput original = g_origSendInput ? g_origSendInput : g_user32SendInput;
    if (!original) return 0;  // cannot happen: resolved at initialisation

    if (!g_firstCallSeen.exchange(true, std::memory_order_relaxed)) {
        g_firstCallInputs.store(cInputs, std::memory_order_relaxed);
        g_pendingLogFlags.fetch_or(kLogFirstCall);
        SetEvent(g_wakeEvent);
    }

    if (!pInputs || cInputs == 0 || cbSize != static_cast<int>(sizeof(INPUT))) {
        return original(cInputs, pInputs, cbSize);
    }

    if (!g_enabled.load(std::memory_order_relaxed) ||
        !g_helperReady.load(std::memory_order_relaxed)) {
        return original(cInputs, pInputs, cbSize);
    }

    if (cInputs > ShrvInput::kMaxInputsPerPacket) {
        UINT done = 0;
        while (done < cInputs) {
            const UINT chunk = (cInputs - done) < ShrvInput::kMaxInputsPerPacket
                                   ? (cInputs - done)
                                   : ShrvInput::kMaxInputsPerPacket;
            const UINT handled = Hooked_SendInput(chunk, pInputs + done, cbSize);
            if (handled == 0) break;
            done += handled;
        }
        return done;
    }

    if (!ShouldForward(pInputs, cInputs)) {
        return original(cInputs, pInputs, cbSize);
    }

    if (!RingPush(pInputs, cInputs)) {
        // RingPush already evicted stale pure moves; this only triggers when even
        // that is not enough (a long run of state-carrying events). Pure moves are
        // safe to coalesce away, anything with button/key state must not be lost.
        if (BatchIsPureMoves(pInputs, cInputs)) return cInputs;
        return original(cInputs, pInputs, cbSize);
    }

    TrackPressed(pInputs, cInputs);
    SetEvent(g_wakeEvent);
    return cInputs;
}

}  // namespace

// ---------------------------------------------------------------------------
// Entry point (called from dxgi_proxy.cpp once, from a CreateDXGIFactory* call,
// i.e. outside the loader lock).
// ---------------------------------------------------------------------------

void InputForwardInitialize() {
    if (!g_isVrdashboard) return;
    if (g_initialized.exchange(true)) return;

    if (!ProcessIdToSessionId(GetCurrentProcessId(), &g_mySession)) {
        g_mySession = 0;
    }

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        g_user32SendInput = reinterpret_cast<PFN_SendInput>(GetProcAddress(user32, "SendInput"));
    }

    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (kernel32) {
        g_kernel32OpenProcess =
            reinterpret_cast<PFN_OpenProcess>(GetProcAddress(kernel32, "OpenProcess"));
    }

    g_wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_wakeEvent || !g_stopEvent) {
        ProxyLog("Input forward: failed to create events, feature disabled");
        return;
    }

    ReloadConfig(false);
    ShrvVersion::LogVersionBanner(ProxyLog, L"dxgi");
    ProxyLog("Input forward: initialized (session=%lu, enable_admin_input=%d, helper=%s)",
             g_mySession, g_enabled.load() ? 1 : 0,
             g_enabled.load() ? "expected" : "not requested");

    RegisterDllNotification();
    {
        std::wstring names;
        const int patched = PatchAllLoadedModules(&names);
        if (patched > 0) {
            g_patchedModules.store(patched, std::memory_order_release);
            ProxyLog("SendInput IAT hooked in %d module(s): %ls", patched, names.c_str());
        }
    }
    FlushPendingLogs();

    g_senderThread = CreateThread(nullptr, 0, &SenderThread, nullptr, 0, nullptr);
    if (!g_senderThread) {
        ProxyLog("Input forward: failed to start sender thread");
    }
}
