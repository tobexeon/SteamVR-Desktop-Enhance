// SteamVR Desktop Enhance - elevated input forwarding wire protocol.
// Shared by both sides:
//   * dxgi.dll                (client, injected into vrdashboard.exe, medium IL)
//   * sde_input_helper.exe (server, started by a scheduled task, high IL)
//
// Every message is a MsgHeader followed by a payload. All structures are POD,
// 8-byte packed so that an INPUT array can be memcpy'd straight out of the pipe.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>

namespace ShrvInput {

// Bump this whenever the wire layout changes. Both sides refuse to talk to a
// peer with a different version (protects against a stale helper exe).
constexpr uint32_t kProtocolVersion = 1;

// 'SHRV' - little endian, first field on the wire.
constexpr uint32_t kMagic = 0x56524853u;

// SendInput() is documented to accept at most 64 events per call in practice;
// keeping the same ceiling here bounds the message size (8 + 8 + 64 * 40).
constexpr uint32_t kMaxInputsPerPacket = 64;

constexpr uint32_t kPipeBufferSize = 8192;

// \\.\pipe\SteamVRDesktopEnhance_Input_v1_s<sessionId>
constexpr wchar_t kPipeNamePrefix[] = L"\\\\.\\pipe\\SteamVRDesktopEnhance_Input_v1_s";

enum class MsgType : uint16_t {
    HandshakeReq  = 1,
    HandshakeResp = 2,
    InputBatch    = 3,
    ReleaseAll    = 4,
};

#pragma pack(push, 8)
struct MsgHeader {
    uint32_t magic;
    uint16_t type;
    uint16_t payloadBytes;
};

struct HandshakeReq {
    uint32_t protocolVersion;
    uint32_t clientPid;
    uint32_t clientSession;
    uint32_t inputStructSize;
};

struct HandshakeResp {
    uint32_t protocolVersion;
    uint32_t status;      // one of the kStatus* values below
    uint32_t serverPid;
    uint32_t reserved;
};

struct InputBatchHeader {
    uint32_t count;
    uint32_t inputStructSize;
};
#pragma pack(pop)

constexpr uint32_t kStatusOk              = 0;
constexpr uint32_t kStatusDenied          = 1;
constexpr uint32_t kStatusVersionMismatch = 2;

inline void BuildPipeName(wchar_t* buf, size_t cch, DWORD sessionId) {
    swprintf_s(buf, cch, L"%s%lu", kPipeNamePrefix, sessionId);
}

// Registry key (HKLM, therefore read-only for standard users) holding the only
// client image path the helper is willing to serve.
constexpr wchar_t kRegKeyPath[]      = L"SOFTWARE\\SteamVRDesktopEnhance";
constexpr wchar_t kRegAllowedClient[] = L"AllowedClientPath";

}  // namespace ShrvInput
