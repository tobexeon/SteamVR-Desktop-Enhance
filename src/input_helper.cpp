// SteamVR Desktop View - elevated input helper.
//
// A tiny resident process that is started by the "SteamVRDesktopEnhanceInput"
// scheduled task (current user, RunLevel=Highest, interactive session). It owns
// a session-scoped named pipe; dxgi.dll inside vrdashboard.exe hands it the
// INPUT batches that are aimed at high-integrity windows, and the helper performs
// the real SendInput() call from a high-integrity context, which is the only way
// to get past UIPI.
//
// Security posture (this process is a medium -> high integrity bridge, so it is
// deliberately paranoid):
//   * lives in %ProgramFiles%\SteamVR Desktop Enhance (writable by administrators only),
//   * pipe DACL grants access to the current user SID only, one instance, remote
//     clients rejected,
//   * every connection is checked for: same user SID, same session, image path
//     equal to the installer-recorded HKLM AllowedClientPath, and a valid Valve
//     Authenticode signature on that image,
//   * refuses to inject while the input desktop is not "Default" (UAC consent /
//     lock screen),
//   * tracks every pressed button/key and releases them if the client vanishes,
//     so a crashed client can never leave a button stuck down.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <cstdint>
#include <cwchar>
#include <mutex>
#include <string>
#include <vector>

#include "input_ipc.h"
#include "version.h"

namespace {

HANDLE g_logMutex = nullptr;
std::wstring g_logPath;
DWORD g_mySession = 0;
std::wstring g_allowedClientPath;

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

void HelperLog(const char* fmt, ...) {
    if (!g_logMutex) return;
    WaitForSingleObject(g_logMutex, 1000);

    FILE* file = nullptr;
    if (_wfopen_s(&file, g_logPath.c_str(), L"a") == 0 && file) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        fprintf(file, "[%04d-%02d-%02d %02d:%02d:%02d.%03d][pid=%lu] ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                st.wMilliseconds, GetCurrentProcessId());
        va_list args;
        va_start(args, fmt);
        vfprintf(file, fmt, args);
        va_end(args);
        fprintf(file, "\n");
        fclose(file);
    }
    ReleaseMutex(g_logMutex);
}

void InitLog() {
    wchar_t tempDir[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, tempDir)) return;
    g_logPath = std::wstring(tempDir) + L"steamvr_desktop_enhance_helper.log";

    // Keep the log bounded: a fresh session is allowed to start from scratch once
    // the previous one grew past 512 KiB.
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &fad)) {
        const uint64_t size = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        if (size > 512 * 1024) DeleteFileW(g_logPath.c_str());
    }
    g_logMutex = CreateMutexW(nullptr, FALSE, nullptr);
}

// ---------------------------------------------------------------------------
// Press tracking
// ---------------------------------------------------------------------------

struct PressTracker {
    uint32_t mouseDown = 0;   // bit0 L, bit1 R, bit2 M, bit3 X1, bit4 X2
    bool keyDown[512] = {};   // 0..255 = virtual keys, 256..511 = scan codes
};

PressTracker g_pressed;
uint64_t g_injectedBatches = 0;

int KeySlot(const KEYBDINPUT& ki) {
    if (ki.dwFlags & KEYEVENTF_SCANCODE) return 256 + (ki.wScan & 0xFF);
    if (ki.wVk == 0) return -1;  // VK 0 means "mouse button" in SendInput
    return ki.wVk & 0xFF;
}

void TrackInjected(const INPUT* inputs, UINT count) {
    for (UINT i = 0; i < count; ++i) {
        const INPUT& e = inputs[i];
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
            const int slot = KeySlot(e.ki);
            if (slot < 0) continue;
            g_pressed.keyDown[slot] = (e.ki.dwFlags & KEYEVENTF_KEYUP) == 0;
        }
    }
}

// Emits the matching UP events for everything still held. Called whenever the
// client disconnects, the desktop changes, or injection is refused.
void ReleaseTrackedInputs() {
    // 5 mouse buttons + 512 key slots is the theoretical maximum.
    INPUT ups[520] = {};
    UINT count = 0;

    auto pushMouseUp = [&](DWORD flag, DWORD data) {
        if (count >= _countof(ups)) return;
        INPUT& e = ups[count++];
        e.type = INPUT_MOUSE;
        e.mi.dwFlags = flag;
        e.mi.mouseData = data;
    };

    if (g_pressed.mouseDown & 0x01) pushMouseUp(MOUSEEVENTF_LEFTUP, 0);
    if (g_pressed.mouseDown & 0x02) pushMouseUp(MOUSEEVENTF_RIGHTUP, 0);
    if (g_pressed.mouseDown & 0x04) pushMouseUp(MOUSEEVENTF_MIDDLEUP, 0);
    if (g_pressed.mouseDown & 0x08) pushMouseUp(MOUSEEVENTF_XUP, XBUTTON1);
    if (g_pressed.mouseDown & 0x10) pushMouseUp(MOUSEEVENTF_XUP, XBUTTON2);

    for (int slot = 0; slot < 512 && count < _countof(ups); ++slot) {
        if (!g_pressed.keyDown[slot]) continue;
        INPUT& e = ups[count++];
        e.type = INPUT_KEYBOARD;
        if (slot >= 256) {
            e.ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_SCANCODE;
            e.ki.wScan = static_cast<WORD>(slot - 256);
        } else {
            e.ki.dwFlags = KEYEVENTF_KEYUP;
            e.ki.wVk = static_cast<WORD>(slot);
        }
    }

    if (count > 0) {
        SendInput(count, ups, sizeof(INPUT));
        HelperLog("Released %u tracked input(s) after client loss", count);
    }
    ZeroMemory(&g_pressed, sizeof(g_pressed));
}

// ---------------------------------------------------------------------------
// Injection guards
// ---------------------------------------------------------------------------

bool IsDefaultInputDesktop() {
    // Only READOBJECTS is needed to read the desktop name; asking for
    // SWITCHDESKTOP would be an unnecessarily strong right.
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) return false;

    wchar_t name[64] = {};
    DWORD needed = 0;
    const bool ok = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) != FALSE;
    CloseDesktop(desktop);
    return ok && _wcsicmp(name, L"Default") == 0;
}

bool InjectSafely(const INPUT* inputs, UINT count) {
    static ULONGLONG lastDesktopCheck = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - lastDesktopCheck >= 500) {
        lastDesktopCheck = now;
        if (!IsDefaultInputDesktop()) {
            // Lock screen / UAC consent UI: never inject there.
            ReleaseTrackedInputs();
            return false;
        }
    }

    const UINT injected = SendInput(count, const_cast<INPUT*>(inputs), sizeof(INPUT));
    TrackInjected(inputs, count);

    ++g_injectedBatches;
    if (g_injectedBatches == 1) {
        HelperLog("First batch injected (%u input(s)) - elevated input path is live", count);
    } else if ((g_injectedBatches % 500) == 0) {
        HelperLog("Still serving: %llu batches injected", g_injectedBatches);
    }

    if (injected != count) {
        static ULONGLONG lastWarn = 0;
        if (now - lastWarn > 5000) {
            lastWarn = now;
            HelperLog("SendInput returned %u/%u (target refused the injection)", injected, count);
        }
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Client authentication
// ---------------------------------------------------------------------------

bool SameUser(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return false;

    BYTE mine[256] = {}, theirs[256] = {};
    DWORD mineLen = 0, theirsLen = 0;
    bool same = false;
    if (GetTokenInformation(token, TokenUser, theirs, sizeof(theirs), &theirsLen)) {
        HANDLE selfToken = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &selfToken)) {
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

// Full Authenticode validation of the client image, signer subject must contain
// "Valve". This is what stops a user-writable Steam library (D:\SteamLibrary\...)
// from turning this helper into a local privilege escalation primitive.
bool VerifyValveSignature(const wchar_t* path) {
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = path;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &fileInfo;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_REVOCATION_CHECK_NONE;

    LONG status = WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);

    bool ok = false;
    if (status == ERROR_SUCCESS) {
        CRYPT_PROVIDER_DATA* provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        if (provider) {
            CRYPT_PROVIDER_SGNR* signer = WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0);
            if (signer && signer->csCertChain > 0 && signer->pasCertChain) {
                wchar_t subject[512] = {};
                if (CertGetNameStringW(signer->pasCertChain[0].pCert,
                                       CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
                                       subject, _countof(subject)) > 1) {
                    ok = wcsstr(subject, L"Valve") != nullptr;
                }
            }
        }
    }

    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    return ok;
}

bool VerifyClient(HANDLE pipe, DWORD* outPid) {
    ULONG pid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &pid)) {
        HelperLog("Client rejected: cannot resolve client pid");
        return false;
    }
    *outPid = pid;

    DWORD session = 0;
    if (!ProcessIdToSessionId(pid, &session) || session != g_mySession) {
        HelperLog("Client %lu rejected: session mismatch", pid);
        return false;
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        HelperLog("Client %lu rejected: OpenProcess failed (%lu)", pid, GetLastError());
        return false;
    }

    bool ok = SameUser(process);

#ifdef SHRV_TEST_ALLOW_ANY_CLIENT
    // Test builds only (never shipped): skip the image path + signature gate so the
    // wire protocol can be exercised by a local fixture.
    if (ok) HelperLog("TEST BUILD: skipping image path and signature checks for pid %lu", pid);
    CloseHandle(process);
    return ok;
#endif

    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    if (ok) {
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
            if (g_allowedClientPath.empty()) {
                HelperLog("Client %lu rejected: AllowedClientPath is not configured", pid);
                ok = false;
            } else if (_wcsicmp(path, g_allowedClientPath.c_str()) != 0) {
                HelperLog("Client %lu rejected: unexpected image %ls", pid, path);
                ok = false;
            }
        } else {
            HelperLog("Client %lu rejected: cannot resolve image path (%lu)", pid, GetLastError());
            ok = false;
        }
    } else {
        HelperLog("Client %lu rejected: different user", pid);
    }

    CloseHandle(process);

    if (ok) {
        ok = VerifyValveSignature(path);
        if (!ok) HelperLog("Client %lu rejected: no valid Valve signature on %ls", pid, path);
    }

    if (ok) HelperLog("Client verified (pid=%lu, image=%ls, signature=Valve)", pid, path);
    return ok;
}

// ---------------------------------------------------------------------------
// Pipe server
// ---------------------------------------------------------------------------

// Reads and validates the handshake the client sends right after connecting.
bool ReadHandshake(HANDLE pipe, uint32_t* clientPid, uint32_t* status) {
    BYTE request[sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::HandshakeReq)] = {};
    DWORD read = 0;
    *status = ShrvInput::kStatusDenied;

    if (!ReadFile(pipe, request, sizeof(request), &read, nullptr)) {
        HelperLog("Handshake read failed (%lu)", GetLastError());
        return false;
    }
    if (read < sizeof(request)) {
        HelperLog("Handshake truncated (%lu bytes)", read);
        return false;
    }

    const auto* header = reinterpret_cast<const ShrvInput::MsgHeader*>(request);
    if (header->magic != ShrvInput::kMagic ||
        header->type != static_cast<uint16_t>(ShrvInput::MsgType::HandshakeReq)) {
        HelperLog("Handshake malformed (magic=0x%08x type=%u)", header->magic, header->type);
        return false;
    }

    const auto* hello = reinterpret_cast<const ShrvInput::HandshakeReq*>(
        request + sizeof(ShrvInput::MsgHeader));
    *clientPid = hello->clientPid;

    if (hello->protocolVersion != ShrvInput::kProtocolVersion) {
        HelperLog("Handshake rejected: protocol %u != %u", hello->protocolVersion,
                  ShrvInput::kProtocolVersion);
        *status = ShrvInput::kStatusVersionMismatch;
        return false;
    }
    if (hello->inputStructSize != sizeof(INPUT)) {
        HelperLog("Handshake rejected: INPUT size %u != %u", hello->inputStructSize,
                  static_cast<uint32_t>(sizeof(INPUT)));
        return false;
    }

    *status = ShrvInput::kStatusOk;
    return true;
}

void SendHandshakeResponse(HANDLE pipe, uint32_t status) {
    ShrvInput::MsgHeader header{};
    ShrvInput::HandshakeResp response{};
    header.magic = ShrvInput::kMagic;
    header.type = static_cast<uint16_t>(ShrvInput::MsgType::HandshakeResp);
    header.payloadBytes = sizeof(response);
    response.protocolVersion = ShrvInput::kProtocolVersion;
    response.status = status;
    response.serverPid = GetCurrentProcessId();

    BYTE buffer[sizeof(header) + sizeof(response)] = {};
    memcpy(buffer, &header, sizeof(header));
    memcpy(buffer + sizeof(header), &response, sizeof(response));

    DWORD written = 0;
    if (WriteFile(pipe, buffer, sizeof(buffer), &written, nullptr)) {
        FlushFileBuffers(pipe);
    }
}

void ServeClient(HANDLE pipe) {
    std::vector<BYTE> buffer(ShrvInput::kPipeBufferSize);

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            const DWORD err = GetLastError();
            if (err != ERROR_BROKEN_PIPE && err != ERROR_PIPE_NOT_CONNECTED && err != ERROR_OPERATION_ABORTED) {
                HelperLog("ReadFile failed (%lu), dropping client", err);
            }
            return;
        }
        if (read < sizeof(ShrvInput::MsgHeader)) return;

        const auto* header = reinterpret_cast<const ShrvInput::MsgHeader*>(buffer.data());
        if (header->magic != ShrvInput::kMagic) {
            HelperLog("Protocol error: bad magic 0x%08x", header->magic);
            return;
        }

        if (header->type == static_cast<uint16_t>(ShrvInput::MsgType::InputBatch)) {
            if (read < sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader)) return;

            const auto* batch = reinterpret_cast<const ShrvInput::InputBatchHeader*>(
                buffer.data() + sizeof(ShrvInput::MsgHeader));
            if (batch->count == 0 || batch->count > ShrvInput::kMaxInputsPerPacket ||
                batch->inputStructSize != sizeof(INPUT)) {
                HelperLog("Protocol error: count=%u structSize=%u", batch->count, batch->inputStructSize);
                return;
            }

            const size_t needed = sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader) +
                                  batch->count * sizeof(INPUT);
            if (read < needed) {
                HelperLog("Protocol error: truncated batch");
                return;
            }

            const auto* inputs = reinterpret_cast<const INPUT*>(
                buffer.data() + sizeof(ShrvInput::MsgHeader) + sizeof(ShrvInput::InputBatchHeader));
            InjectSafely(inputs, batch->count);
        } else if (header->type == static_cast<uint16_t>(ShrvInput::MsgType::ReleaseAll)) {
            ReleaseTrackedInputs();
        } else {
            HelperLog("Protocol error: unexpected message type %u", header->type);
            return;
        }
    }
}

PSECURITY_DESCRIPTOR BuildPipeSecurityDescriptor() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return nullptr;

    BYTE buffer[256] = {};
    DWORD needed = 0;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &needed)) {
        LPWSTR sidString = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &sidString)) {
            std::wstring sddl = L"D:(A;;GA;;;";
            sddl += sidString;
            sddl += L")";
            ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr);
            LocalFree(sidString);
        }
    }
    CloseHandle(token);
    return descriptor;
}

void LoadAllowedClientPath() {
    wchar_t value[MAX_PATH * 2] = {};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, ShrvInput::kRegKeyPath, ShrvInput::kRegAllowedClient,
                     RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS) {
        g_allowedClientPath.assign(value);
    }
    HelperLog("Allowed client path: %ls", g_allowedClientPath.empty() ? L"<not configured>" : g_allowedClientPath.c_str());
}

HANDLE CreateServerPipe() {
    wchar_t pipeName[128] = {};
    ShrvInput::BuildPipeName(pipeName, _countof(pipeName), g_mySession);

    PSECURITY_DESCRIPTOR descriptor = BuildPipeSecurityDescriptor();
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    attributes.bInheritHandle = FALSE;

    HANDLE pipe = CreateNamedPipeW(
        pipeName,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        ShrvInput::kPipeBufferSize,
        ShrvInput::kPipeBufferSize,
        0,
        &attributes);

    if (descriptor) LocalFree(descriptor);
    return pipe;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    InitLog();

    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\SteamVRDesktopEnhance_Helper_Mutex");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HelperLog("Another helper instance is already running, exiting");
        return 0;
    }

    if (!ProcessIdToSessionId(GetCurrentProcessId(), &g_mySession)) {
        g_mySession = 0;
    }

    ShrvVersion::LogVersionBanner(HelperLog, L"helper");
    HelperLog("Helper starting (session=%lu)", g_mySession);
    LoadAllowedClientPath();

    HANDLE pipe = CreateServerPipe();
    for (int attempt = 0; pipe == INVALID_HANDLE_VALUE && attempt < 5; ++attempt) {
        HelperLog("CreateNamedPipe failed (%lu), retrying", GetLastError());
        Sleep(1000);
        pipe = CreateServerPipe();
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        HelperLog("Cannot create the input pipe, exiting");
        return 1;
    }

    HelperLog("Listening on pipe for session %lu", g_mySession);

    for (;;) {
        const BOOL connected = ConnectNamedPipe(pipe, nullptr);
        if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
            HelperLog("ConnectNamedPipe failed (%lu), recreating", GetLastError());
            CloseHandle(pipe);
            Sleep(1000);
            pipe = CreateServerPipe();
            if (pipe == INVALID_HANDLE_VALUE) return 1;
            continue;
        }

        DWORD clientPid = 0;
        if (!VerifyClient(pipe, &clientPid)) {
            DisconnectNamedPipe(pipe);
            continue;
        }

        uint32_t status = ShrvInput::kStatusDenied;
        uint32_t handshakePid = 0;
        const bool handshakeOk = ReadHandshake(pipe, &handshakePid, &status);
        SendHandshakeResponse(pipe, status);
        if (!handshakeOk) {
            HelperLog("Client %lu failed the handshake", clientPid);
            DisconnectNamedPipe(pipe);
            continue;
        }

        ServeClient(pipe);

        ReleaseTrackedInputs();
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        HelperLog("Client %lu disconnected", clientPid);
    }
}
