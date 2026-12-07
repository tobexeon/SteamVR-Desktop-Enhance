// SteamVR Desktop View HDR -> SDR Color Fix Proxy (dxgi.dll)
// - Only activates inside "vrdashboard.exe" (SteamVR Desktop View) and "DesktopPlus.exe"
// - 100% passthrough to system C:\Windows\System32\dxgi.dll for vrcompositor.exe, vrserver.exe,
//   vrmonitor.exe, and all other processes (zero impact on VR games / anti-cheat).
// - Transparently upgrades IDXGIOutput1::DuplicateOutput -> IDXGIOutput5::DuplicateOutput1 (FP16 scRGB)
//   when the captured monitor is in Windows HDR mode, reads Windows SDR White Level in real time,
//   applies luminance-preserving wide-gamut compression + ITU-R BT.2390 EETF tone mapping +
//   optional Windows HDR Calibration ICC (MHC2) + 8-bit static triangular dithering.
// - Supports live hot-reload of steamvr_desktop_enhance.ini (~1.5s) without restarting SteamVR.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <io.h>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")

#include "proxy_log.h"
#include "input_forward.h"

using Microsoft::WRL::ComPtr;

// -------------------- Forwarded export pointers --------------------
extern "C" {
    FARPROC g_orig_ApplyCompatResolutionQuirking = nullptr;
    FARPROC g_orig_CompatString = nullptr;
    FARPROC g_orig_CompatValue = nullptr;
    FARPROC g_orig_DXGID3D10CreateDevice = nullptr;
    FARPROC g_orig_DXGID3D10CreateLayeredDevice = nullptr;
    FARPROC g_orig_DXGID3D10GetLayeredDeviceSize = nullptr;
    FARPROC g_orig_DXGID3D10RegisterLayers = nullptr;
    FARPROC g_orig_DXGIDeclareAdapterRemovalSupport = nullptr;
    FARPROC g_orig_DXGIDisableVBlankVirtualization = nullptr;
    FARPROC g_orig_DXGIDumpJournal = nullptr;
    FARPROC g_orig_DXGIGetDebugInterface1 = nullptr;
    FARPROC g_orig_DXGIReportAdapterConfiguration = nullptr;
    FARPROC g_orig_PIXBeginCapture = nullptr;
    FARPROC g_orig_PIXEndCapture = nullptr;
    FARPROC g_orig_PIXGetCaptureState = nullptr;
    FARPROC g_orig_SetAppCompatStringPointer = nullptr;
    FARPROC g_orig_UpdateHMDEmulationStatus = nullptr;
}

using PFN_CreateDXGIFactory  = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_DuplicateOutput    = HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput1*, IUnknown*, IDXGIOutputDuplication**);

// Non-static: shared with the input forwarding module through proxy_log.h.
HMODULE g_selfModule = nullptr;
// True only for vrdashboard.exe (SteamVR's own desktop view host).
bool g_isVrdashboard = false;

static HMODULE g_realDxgi = nullptr;
static PFN_CreateDXGIFactory  g_orig_CreateDXGIFactory  = nullptr;
static PFN_CreateDXGIFactory1 g_orig_CreateDXGIFactory1 = nullptr;
static PFN_CreateDXGIFactory2 g_orig_CreateDXGIFactory2 = nullptr;

static bool g_isTargetProcess = false;

static std::once_flag g_initFlag;
static std::mutex g_hookMutex;
static PFN_DuplicateOutput g_orig_DuplicateOutput = nullptr;
static bool g_vtableHooked = false;

// -------------------- Utilities & lightweight diagnostic log --------------------
static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

static std::mutex g_logMutex;
void ProxyLog(const char* fmt, ...) {
    if (!g_isTargetProcess) return;
    std::lock_guard<std::mutex> lk(g_logMutex);
    wchar_t tempDir[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, tempDir)) return;
    std::wstring path = std::wstring(tempDir) + L"steamvr_desktop_enhance.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a") != 0 || !f) return;

    // Bound the file: rotate in place once it passes 1 MB so months of desktop-view
    // sessions cannot grow it without limit (the diag tool only reads the tail).
    if (_ftelli64(f) > 1024 * 1024) {
        _chsize_s(_fileno(f), 0);
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d][pid=%lu] ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

static bool EndsWithCaseInsensitive(const std::wstring& str, const std::wstring& suffix) {
    if (str.size() < suffix.size()) return false;
    return _wcsicmp(str.c_str() + (str.size() - suffix.size()), suffix.c_str()) == 0;
}

static std::wstring GetSelfDirectory() {
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(g_selfModule, path, MAX_PATH)) return L"";
    std::wstring s(path);
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : s.substr(0, pos);
}

static void EnsureRealDxgiLoaded() {
    std::call_once(g_initFlag, []() {
        wchar_t procPath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, procPath, MAX_PATH)) {
            std::wstring p(procPath);
            if (EndsWithCaseInsensitive(p, L"\\vrdashboard.exe")) {
                g_isTargetProcess = true;
                g_isVrdashboard = true;
            } else if (EndsWithCaseInsensitive(p, L"\\DesktopPlus.exe")) {
                g_isTargetProcess = true;
            }
        }
        wchar_t envBuf[16] = {};
        if (GetEnvironmentVariableW(L"STEAMVR_HDR_PROXY_FORCE", envBuf, 16) > 0 && envBuf[0] == L'1') {
            g_isTargetProcess = true;
        }

        wchar_t sysDir[MAX_PATH] = {};
        GetSystemDirectoryW(sysDir, MAX_PATH);
        std::wstring realPath = std::wstring(sysDir) + L"\\dxgi.dll";
        g_realDxgi = LoadLibraryW(realPath.c_str());
        if (!g_realDxgi) return;

        g_orig_ApplyCompatResolutionQuirking    = GetProcAddress(g_realDxgi, "ApplyCompatResolutionQuirking");
        g_orig_CompatString                     = GetProcAddress(g_realDxgi, "CompatString");
        g_orig_CompatValue                      = GetProcAddress(g_realDxgi, "CompatValue");
        g_orig_DXGID3D10CreateDevice            = GetProcAddress(g_realDxgi, "DXGID3D10CreateDevice");
        g_orig_DXGID3D10CreateLayeredDevice     = GetProcAddress(g_realDxgi, "DXGID3D10CreateLayeredDevice");
        g_orig_DXGID3D10GetLayeredDeviceSize    = GetProcAddress(g_realDxgi, "DXGID3D10GetLayeredDeviceSize");
        g_orig_DXGID3D10RegisterLayers          = GetProcAddress(g_realDxgi, "DXGID3D10RegisterLayers");
        g_orig_DXGIDeclareAdapterRemovalSupport = GetProcAddress(g_realDxgi, "DXGIDeclareAdapterRemovalSupport");
        g_orig_DXGIDisableVBlankVirtualization  = GetProcAddress(g_realDxgi, "DXGIDisableVBlankVirtualization");
        g_orig_DXGIDumpJournal                  = GetProcAddress(g_realDxgi, "DXGIDumpJournal");
        g_orig_DXGIGetDebugInterface1           = GetProcAddress(g_realDxgi, "DXGIGetDebugInterface1");
        g_orig_DXGIReportAdapterConfiguration   = GetProcAddress(g_realDxgi, "DXGIReportAdapterConfiguration");
        g_orig_PIXBeginCapture                  = GetProcAddress(g_realDxgi, "PIXBeginCapture");
        g_orig_PIXEndCapture                    = GetProcAddress(g_realDxgi, "PIXEndCapture");
        g_orig_PIXGetCaptureState               = GetProcAddress(g_realDxgi, "PIXGetCaptureState");
        g_orig_SetAppCompatStringPointer        = GetProcAddress(g_realDxgi, "SetAppCompatStringPointer");
        g_orig_UpdateHMDEmulationStatus         = GetProcAddress(g_realDxgi, "UpdateHMDEmulationStatus");

        g_orig_CreateDXGIFactory  = reinterpret_cast<PFN_CreateDXGIFactory>(GetProcAddress(g_realDxgi, "CreateDXGIFactory"));
        g_orig_CreateDXGIFactory1 = reinterpret_cast<PFN_CreateDXGIFactory1>(GetProcAddress(g_realDxgi, "CreateDXGIFactory1"));
        g_orig_CreateDXGIFactory2 = reinterpret_cast<PFN_CreateDXGIFactory2>(GetProcAddress(g_realDxgi, "CreateDXGIFactory2"));
    });
}

// -------------------- Configuration & optional Windows HDR Calibration ICC (MHC2) parser --------------------
struct HdrConfig {
    int toneMapMode = 0;          // 0=Balanced BT.2390, 1=Cinema/Video BT.2390, 2=Desktop Classic
    float contrast = 1.0f;        // 0.8 ~ 1.3
    float saturation = 1.0f;      // 0.5 ~ 1.5
    float highlightDesat = 0.35f; // 0.0 ~ 1.0
    float iccStrength = 0.6f;     // 0.0 ~ 2.0

    bool iccLoaded = false;
    float minLumNits = 0.0f;
    float maxLumNits = 1000.0f;
    float rgbMat[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }
    };
};

static uint32_t ReadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
static int32_t ReadBES32(const uint8_t* p) {
    return static_cast<int32_t>(ReadBE32(p));
}

static void MatMul3x3(const double A[3][3], const double B[3][3], double Out[3][3]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double s = 0.0;
            for (int k = 0; k < 3; ++k) s += A[i][k] * B[k][j];
            Out[i][j] = s;
        }
    }
}

static float ReadIniFloat(const std::wstring& iniPath, const wchar_t* key, float defVal, float minVal, float maxVal) {
    wchar_t buf[64] = {};
    wchar_t defStr[32] = {};
    swprintf_s(defStr, L"%.4f", defVal);
    GetPrivateProfileStringW(L"HDR", key, defStr, buf, ARRAYSIZE(buf), iniPath.c_str());
    float v = static_cast<float>(_wtof(buf));
    return std::clamp(v, minVal, maxVal);
}

static bool GetFileWriteTime(const std::wstring& path, uint64_t& outTime) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        outTime = 0;
        return false;
    }
    outTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    return true;
}

static HdrConfig LoadHdrConfig() {
    HdrConfig cfg;
    std::wstring selfDir = GetSelfDirectory();
    std::wstring iniPath = selfDir + L"\\steamvr_desktop_enhance.ini";

    cfg.toneMapMode    = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"HDR", L"tone_map_mode", 0, iniPath.c_str())), 0, 2);
    cfg.contrast       = ReadIniFloat(iniPath, L"contrast", 1.0f, 0.8f, 1.3f);
    cfg.saturation     = ReadIniFloat(iniPath, L"saturation", 1.0f, 0.5f, 1.5f);
    cfg.highlightDesat = ReadIniFloat(iniPath, L"highlight_desat", 0.35f, 0.0f, 1.0f);
    cfg.iccStrength    = ReadIniFloat(iniPath, L"icc_strength", 0.6f, 0.0f, 2.0f);

    int enableIcc = GetPrivateProfileIntW(L"HDR", L"enable_icc", 0, iniPath.c_str());
    wchar_t iccPathBuf[512] = {};
    DWORD got = GetPrivateProfileStringW(L"HDR", L"icc_path", L"", iccPathBuf, ARRAYSIZE(iccPathBuf), iniPath.c_str());

    if (!enableIcc || got == 0 || iccPathBuf[0] == L'\0') {
        ProxyLog("Config loaded: mode=%d contrast=%.2f sat=%.2f hiDesat=%.2f ICC=disabled",
               cfg.toneMapMode, cfg.contrast, cfg.saturation, cfg.highlightDesat);
        return cfg;
    }

    std::wstring resolvedPath(iccPathBuf);
    if (resolvedPath.find(L':') == std::wstring::npos &&
        !(resolvedPath.size() >= 2 && resolvedPath[0] == L'\\' && resolvedPath[1] == L'\\')) {
        resolvedPath = selfDir + L"\\" + resolvedPath;
    }

    FILE* f = nullptr;
    if (_wfopen_s(&f, resolvedPath.c_str(), L"rb") != 0 || !f) {
        ProxyLog("Config loaded: mode=%d (ICC file not found: %s, fallback to identity matrix)",
               cfg.toneMapMode, WideToUtf8(resolvedPath).c_str());
        return cfg;
    }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz < 144 || fsz > 1024 * 1024) {
        fclose(f);
        ProxyLog("ICC file size invalid: %ld", fsz);
        return cfg;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(fsz));
    if (fread(raw.data(), 1, raw.size(), f) != raw.size()) {
        fclose(f);
        return cfg;
    }
    fclose(f);

    uint32_t tagCount = ReadBE32(raw.data() + 128);
    if (132 + tagCount * 12 > raw.size()) return cfg;

    for (uint32_t i = 0; i < tagCount; ++i) {
        const uint8_t* entry = raw.data() + 132 + i * 12;
        if (memcmp(entry, "MHC2", 4) != 0) continue;
        uint32_t off = ReadBE32(entry + 4);
        uint32_t sz = ReadBE32(entry + 8);
        if (off + sz > raw.size() || sz < 36) break;

        const uint8_t* mhc = raw.data() + off;
        float minLum = ReadBES32(mhc + 12) / 65536.0f;
        float maxLum = ReadBES32(mhc + 16) / 65536.0f;
        int32_t matOff = ReadBES32(mhc + 20);

        if (maxLum >= 100.0f && maxLum <= 10000.0f) {
            cfg.minLumNits = std::max(0.0f, minLum);
            cfg.maxLumNits = maxLum;
        }

        if (matOff >= 36 && static_cast<uint32_t>(matOff + 48) <= sz) {
            double M_xyz[3][3] = {};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    M_xyz[r][c] = ReadBES32(mhc + matOff + (r * 4 + c) * 4) / 65536.0;
                }
            }
            static const double kSrgbToXyz[3][3] = {
                { 0.4124564, 0.3575761, 0.1804375 },
                { 0.2126729, 0.7151522, 0.0721750 },
                { 0.0193339, 0.1191920, 0.9503041 }
            };
            static const double kXyzToSrgb[3][3] = {
                {  3.2404542, -1.5371385, -0.4985314 },
                { -0.9692660,  1.8760108,  0.0415560 },
                {  0.0556434, -0.2040259,  1.0572252 }
            };
            double tmp[3][3] = {}, mrgb[3][3] = {};
            MatMul3x3(M_xyz, kSrgbToXyz, tmp);
            MatMul3x3(kXyzToSrgb, tmp, mrgb);

            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    double ident = (r == c) ? 1.0 : 0.0;
                    cfg.rgbMat[r][c] = static_cast<float>(ident + (mrgb[r][c] - ident) * cfg.iccStrength);
                }
            }
            cfg.iccLoaded = true;
            ProxyLog("Loaded ICC MHC2: %s (min=%.2f nits, max=%.2f nits, strength=%.2f)",
                   WideToUtf8(resolvedPath).c_str(), cfg.minLumNits, cfg.maxLumNits, cfg.iccStrength);
        }
        break;
    }
    return cfg;
}

// -------------------- Query Windows SDR White Level --------------------
static float QuerySdrWhiteMultiplier(const wchar_t* gdiDeviceName) {
    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS) {
        return 3.0f;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) != ERROR_SUCCESS) {
        return 3.0f;
    }
    for (UINT32 i = 0; i < numPaths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
        srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        srcName.header.size = sizeof(srcName);
        srcName.header.adapterId = paths[i].sourceInfo.adapterId;
        srcName.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) continue;
        if (_wcsicmp(srcName.viewGdiDeviceName, gdiDeviceName) != 0) continue;

        DISPLAYCONFIG_SDR_WHITE_LEVEL sdrWhite{};
        sdrWhite.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        sdrWhite.header.size = sizeof(sdrWhite);
        sdrWhite.header.adapterId = paths[i].targetInfo.adapterId;
        sdrWhite.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&sdrWhite.header) == ERROR_SUCCESS && sdrWhite.SDRWhiteLevel >= 1000) {
            return static_cast<float>(sdrWhite.SDRWhiteLevel) / 1000.0f;
        }
    }
    return 3.0f;
}

// -------------------- HLSL Shader: scRGB FP16 / PQ10 -> BT.2390 + GamutMap + ICC -> sRGB BGRA8 --------------------
static const char* kToneMapHlsl = R"(
cbuffer Params : register(b0) {
    float sdrWhiteMultiplier;
    float isPqInput;
    float targetMaxNits;
    float toneMapMode;
    float contrast;
    float saturation;
    float highlightDesat;
    float pad0;
    float4 matRow0;
    float4 matRow1;
    float4 matRow2;
};

Texture2D<float4> gSrc : register(t0);

struct VSOut {
    float4 pos : SV_POSITION;
};

VSOut main_vs(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 pqToLinearNits(float3 pq) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float3 p = pow(clamp(pq, 0.0, 1.0), 1.0 / m2);
    float3 num = max(p - c1, 0.0);
    float3 den = max(c2 - c3 * p, 1e-6);
    return pow(num / den, 1.0 / m1) * 10000.0;
}

float linearNitsToPq(float nits) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float y = pow(max(nits, 0.0) / 10000.0, m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

float pqScalarToLinearNits(float pq) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float p = pow(clamp(pq, 0.0, 1.0), 1.0 / m2);
    float num = max(p - c1, 0.0);
    float den = max(c2 - c3 * p, 1e-6);
    return pow(num / den, 1.0 / m1) * 10000.0;
}

float3 bt2020ToBt709(float3 c) {
    float3 r;
    r.r =  1.6604910 * c.r - 0.5876411 * c.g - 0.0728499 * c.b;
    r.g = -0.1245505 * c.r + 1.1328999 * c.g - 0.0083494 * c.b;
    r.b = -0.0181508 * c.r - 0.1005789 * c.g + 1.1187297 * c.b;
    return r;
}

float3 gamutMapSoft(float3 c) {
    float minC = min(c.r, min(c.g, c.b));
    if (minC < 0.0) {
        float L = dot(c, float3(0.2126, 0.7152, 0.0722));
        if (L <= 1e-6) {
            return float3(0.0, 0.0, 0.0);
        }
        float t = saturate(L / (L - minC));
        c = lerp(float3(L, L, L), c, t);
    }
    return max(c, 0.0);
}

float bt2390Eetf(float E1, float maxSourcePq, float maxTargetPq, float ksBias) {
    if (maxSourcePq <= maxTargetPq + 1e-5) {
        return min(E1, maxTargetPq);
    }
    float E = clamp(E1 / maxSourcePq, 0.0, 1.0);
    float maxLum = clamp(maxTargetPq / maxSourcePq, 0.1, 0.999);
    float KS = clamp(1.5 * maxLum - 0.5 + ksBias, 0.0, maxLum - 0.02);
    if (E <= KS) {
        return E1;
    }
    float t = (E - KS) / max(1.0 - KS, 1e-5);
    float t2 = t * t;
    float t3 = t2 * t;
    float P = (2.0 * t3 - 3.0 * t2 + 1.0) * KS
            + (t3 - 2.0 * t2 + t) * (1.0 - KS)
            + (-2.0 * t3 + 3.0 * t2) * maxLum;
    return P * maxSourcePq;
}

float3 linearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}

float ignDither(float2 pos) {
    float n1 = frac(52.9829189 * frac(dot(pos, float2(0.06711056, 0.00583715))));
    float n2 = frac(52.9829189 * frac(dot(pos + float2(17.0, 31.0), float2(0.06711056, 0.00583715))));
    return (n1 - n2) * (0.5 / 255.0);
}

float4 main_ps(VSOut input) : SV_TARGET {
    int3 coord = int3(int2(input.pos.xy), 0);
    float3 src = gSrc.Load(coord).rgb;

    float sdrWhiteNits = max(sdrWhiteMultiplier * 80.0, 40.0);
    float3 cNits;
    if (isPqInput > 0.5) {
        cNits = bt2020ToBt709(pqToLinearNits(src));
    } else {
        cNits = src * 80.0;
    }

    cNits = gamutMapSoft(cNits);

    float3 calNits;
    calNits.r = dot(matRow0.xyz, cNits);
    calNits.g = dot(matRow1.xyz, cNits);
    calNits.b = dot(matRow2.xyz, cNits);
    cNits = gamutMapSoft(calNits);

    float3 c;
    if (toneMapMode > 1.5) {
        c = cNits / sdrWhiteNits;
        float maxPeak = max(targetMaxNits / sdrWhiteNits, 1.5);
        float peak = max(c.r, max(c.g, c.b));
        const float knee = 0.95;
        if (peak > knee) {
            float excess = peak - knee;
            float headroom = 1.0 - knee;
            float softScale = max(0.08, (maxPeak - knee) * 0.14);
            float mapped = knee + headroom * (excess / (excess + softScale));
            c *= (mapped / peak);
        }
    } else {
        float ksBias = (toneMapMode < 0.5) ? 0.055 : 0.0;
        float srcMaxNits = max(targetMaxNits * 1.45, 1000.0);
        float dstMaxNits = sdrWhiteNits;

        float origLum = dot(cNits, float3(0.2126, 0.7152, 0.0722));
        float maxChan = max(cNits.r, max(cNits.g, cNits.b));
        float keyLum = max(origLum, maxChan * 0.45);

        float srcMaxPq = linearNitsToPq(srcMaxNits);
        float dstMaxPq = linearNitsToPq(dstMaxNits);
        float E1 = linearNitsToPq(keyLum);
        float E2 = bt2390Eetf(E1, srcMaxPq, dstMaxPq, ksBias);
        float mappedLum = pqScalarToLinearNits(E2);
        float scale = (keyLum > 1e-5) ? (mappedLum / keyLum) : 1.0;

        c = (cNits * scale) / dstMaxNits;

        float outMax = max(c.r, max(c.g, c.b));
        float outLum = saturate(dot(c, float3(0.2126, 0.7152, 0.0722)));
        if (outMax > 1.0) {
            float excess = outMax - 1.0;
            float denom = max(outMax - outLum, 1e-5);
            float blend = saturate(excess / denom);
            c = lerp(c, float3(outLum, outLum, outLum), blend);
            float postMax = max(c.r, max(c.g, c.b));
            if (postMax > 1.0) c /= postMax;
        }

        if (highlightDesat > 0.001 && keyLum > dstMaxNits * 1.15) {
            float hiFactor = saturate((keyLum / dstMaxNits - 1.15) / 3.5);
            float l2 = dot(c, float3(0.2126, 0.7152, 0.0722));
            c = lerp(c, float3(l2, l2, l2), hiFactor * highlightDesat * 0.55);
        }
    }

    if (abs(saturation - 1.0) > 0.001) {
        float l = dot(c, float3(0.2126, 0.7152, 0.0722));
        c = gamutMapSoft(lerp(float3(l, l, l), c, saturation));
    }
    if (abs(contrast - 1.0) > 0.001) {
        c = max(c, 0.0);
        c = pow(c / 0.18, contrast) * 0.18;
    }

    float3 srgb = linearToSrgb(c);
    srgb = saturate(srgb + ignDither(input.pos.xy));
    return float4(srgb, 1.0);
}
)";

struct ToneMapCB {
    float sdrWhiteMultiplier;
    float isPqInput;
    float targetMaxNits;
    float toneMapMode;
    float contrast;
    float saturation;
    float highlightDesat;
    float pad0;
    float matRow0[4];
    float matRow1[4];
    float matRow2[4];
};
static_assert(sizeof(ToneMapCB) % 16 == 0, "ToneMapCB must be 16-byte aligned");

// -------------------- COM wrapper: HDR -> SDR Duplication --------------------
class HdrToneMapDuplication final : public IDXGIOutputDuplication {
public:
    HdrToneMapDuplication(IDXGIOutputDuplication* realDup, ID3D11Device* device, const wchar_t* deviceName)
        : m_refCount(1), m_realDup(realDup), m_device(device), m_deviceName(deviceName ? deviceName : L"") {
        m_device->GetImmediateContext(&m_context);
        m_sdrWhiteMult = QuerySdrWhiteMultiplier(m_deviceName.c_str());
        m_iniPath = GetSelfDirectory() + L"\\steamvr_desktop_enhance.ini";
        GetFileWriteTime(m_iniPath, m_iniLastWrite);
        m_cfg = LoadHdrConfig();
        m_lastCheckTick = GetTickCount64();
        InitPipeline();
        ProxyLog("HdrToneMapDuplication created for %ls, sdrWhiteMult=%.3f (%.1f nits), mode=%d, iccLoaded=%d, pipelineReady=%d",
               m_deviceName.c_str(), m_sdrWhiteMult, m_sdrWhiteMult * 80.0f,
               m_cfg.toneMapMode, m_cfg.iccLoaded ? 1 : 0, m_pipelineReady ? 1 : 0);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIOutputDuplication)) {
            *ppvObject = static_cast<IDXGIOutputDuplication*>(this);
            AddRef();
            return S_OK;
        }
        return m_realDup->QueryInterface(riid, ppvObject);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refCount; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --m_refCount;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) override {
        return m_realDup->SetPrivateData(Name, DataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) override {
        return m_realDup->SetPrivateDataInterface(Name, pUnknown);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) override {
        return m_realDup->GetPrivateData(Name, pDataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override {
        return m_realDup->GetParent(riid, ppParent);
    }

    void STDMETHODCALLTYPE GetDesc(DXGI_OUTDUPL_DESC* pDesc) override {
        m_realDup->GetDesc(pDesc);
        if (pDesc && m_pipelineReady) {
            pDesc->ModeDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        }
    }

    HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT TimeoutInMilliseconds, DXGI_OUTDUPL_FRAME_INFO* pFrameInfo, IDXGIResource** ppDesktopResource) override {
        ComPtr<IDXGIResource> rawRes;
        HRESULT hr = m_realDup->AcquireNextFrame(TimeoutInMilliseconds, pFrameInfo, &rawRes);
        if (FAILED(hr) || !rawRes || !ppDesktopResource) return hr;

        if (!m_pipelineReady) {
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }

        ComPtr<ID3D11Texture2D> srcTex;
        if (FAILED(rawRes.As(&srcTex)) || !srcTex) {
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }

        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);

        const bool isFp16 = (srcDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
        const bool isPq10 = (srcDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
        if (!isFp16 && !isPq10) {
            if (!m_loggedFormat) {
                m_loggedFormat = true;
                ProxyLog("Passthrough non-HDR frame format=%u (%ux%u)", srcDesc.Format, srcDesc.Width, srcDesc.Height);
            }
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }

        if (!m_loggedFormat) {
            m_loggedFormat = true;
            ProxyLog("Tone-mapping HDR frame format=%u (%ux%u) -> BGRA8_UNORM (mode=%d, ICC=%d)",
                   srcDesc.Format, srcDesc.Width, srcDesc.Height, m_cfg.toneMapMode, m_cfg.iccLoaded ? 1 : 0);
        }

        ULONGLONG now = GetTickCount64();
        if (now - m_lastCheckTick >= 1500) {
            m_lastCheckTick = now;
            float mult = QuerySdrWhiteMultiplier(m_deviceName.c_str());
            if (mult != m_sdrWhiteMult) {
                m_sdrWhiteMult = mult;
                ProxyLog("SDR white level updated: %.3f (%.1f nits)", m_sdrWhiteMult, m_sdrWhiteMult * 80.0f);
            }
            uint64_t wt = 0;
            GetFileWriteTime(m_iniPath, wt);
            if (wt != m_iniLastWrite) {
                m_iniLastWrite = wt;
                ProxyLog("Detected steamvr_desktop_enhance.ini change, hot-reloading...");
                m_cfg = LoadHdrConfig();
            }
        }

        if (!EnsureOutputTexture(srcDesc.Width, srcDesc.Height)) {
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }

        if (!RenderToneMap(srcTex.Get(), srcDesc.Width, srcDesc.Height, isPq10)) {
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }

        HRESULT hrQi = m_outputTex->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(ppDesktopResource));
        if (FAILED(hrQi)) {
            *ppDesktopResource = rawRes.Detach();
            return hr;
        }
        return hr;
    }

    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(UINT DirtyRectsBufferSize, RECT* pDirtyRectsBuffer, UINT* pDirtyRectsBufferSizeRequired) override {
        return m_realDup->GetFrameDirtyRects(DirtyRectsBufferSize, pDirtyRectsBuffer, pDirtyRectsBufferSizeRequired);
    }
    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(UINT MoveRectsBufferSize, DXGI_OUTDUPL_MOVE_RECT* pMoveRectBuffer, UINT* pMoveRectsBufferSizeRequired) override {
        return m_realDup->GetFrameMoveRects(MoveRectsBufferSize, pMoveRectBuffer, pMoveRectsBufferSizeRequired);
    }
    HRESULT STDMETHODCALLTYPE GetFramePointerShape(UINT PointerShapeBufferSize, void* pPointerShapeBuffer, UINT* pPointerShapeBufferSizeRequired, DXGI_OUTDUPL_POINTER_SHAPE_INFO* pPointerShapeInfo) override {
        return m_realDup->GetFramePointerShape(PointerShapeBufferSize, pPointerShapeBuffer, pPointerShapeBufferSizeRequired, pPointerShapeInfo);
    }
    HRESULT STDMETHODCALLTYPE MapDesktopSurface(DXGI_MAPPED_RECT* pLockedRect) override {
        return m_realDup->MapDesktopSurface(pLockedRect);
    }
    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() override {
        return m_realDup->UnMapDesktopSurface();
    }
    HRESULT STDMETHODCALLTYPE ReleaseFrame() override {
        return m_realDup->ReleaseFrame();
    }

private:
    bool InitPipeline() {
        HMODULE hComp = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!hComp) {
            ProxyLog("LoadLibrary d3dcompiler_47.dll failed err=%lu", GetLastError());
            return false;
        }
        auto fnCompile = reinterpret_cast<pD3DCompile>(GetProcAddress(hComp, "D3DCompile"));
        if (!fnCompile) {
            ProxyLog("GetProcAddress D3DCompile failed");
            return false;
        }

        ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
        HRESULT hr = fnCompile(kToneMapHlsl, strlen(kToneMapHlsl), "tonemap.hlsl", nullptr, nullptr,
                               "main_vs", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsBlob, &errBlob);
        if (FAILED(hr)) {
            ProxyLog("VS compile failed hr=0x%08x: %s", hr, errBlob ? (const char*)errBlob->GetBufferPointer() : "");
            return false;
        }
        errBlob.Reset();
        hr = fnCompile(kToneMapHlsl, strlen(kToneMapHlsl), "tonemap.hlsl", nullptr, nullptr,
                       "main_ps", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob);
        if (FAILED(hr)) {
            ProxyLog("PS compile failed hr=0x%08x: %s", hr, errBlob ? (const char*)errBlob->GetBufferPointer() : "");
            return false;
        }

        if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs))) return false;
        if (FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps))) return false;

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = sizeof(ToneMapCB);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_cb))) return false;

        D3D11_RASTERIZER_DESC rsDesc{};
        rsDesc.FillMode = D3D11_FILL_SOLID;
        rsDesc.CullMode = D3D11_CULL_NONE;
        rsDesc.DepthClipEnable = TRUE;
        if (FAILED(m_device->CreateRasterizerState(&rsDesc, &m_rs))) return false;

        D3D11_BLEND_DESC blDesc{};
        blDesc.RenderTarget[0].BlendEnable = FALSE;
        blDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_device->CreateBlendState(&blDesc, &m_blend))) return false;

        D3D11_DEPTH_STENCIL_DESC dsDesc{};
        dsDesc.DepthEnable = FALSE;
        dsDesc.StencilEnable = FALSE;
        if (FAILED(m_device->CreateDepthStencilState(&dsDesc, &m_ds))) return false;

        m_pipelineReady = true;
        return true;
    }

    bool EnsureOutputTexture(UINT w, UINT h) {
        if (m_outputTex && m_width == w && m_height == h) return true;
        m_outputTex.Reset();
        m_outputRtv.Reset();

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_outputTex);
        if (FAILED(hr)) {
            ProxyLog("CreateTexture2D outputTex failed hr=0x%08x", hr);
            return false;
        }
        hr = m_device->CreateRenderTargetView(m_outputTex.Get(), nullptr, &m_outputRtv);
        if (FAILED(hr)) {
            ProxyLog("CreateRenderTargetView failed hr=0x%08x", hr);
            return false;
        }
        m_width = w;
        m_height = h;
        return true;
    }

    bool RenderToneMap(ID3D11Texture2D* srcTex, UINT w, UINT h, bool isPqInput) {
        ComPtr<ID3D11ShaderResourceView> srv;
        HRESULT hr = m_device->CreateShaderResourceView(srcTex, nullptr, &srv);
        if (FAILED(hr)) return false;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_context->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<ToneMapCB*>(mapped.pData);
            cb->sdrWhiteMultiplier = m_sdrWhiteMult;
            cb->isPqInput = isPqInput ? 1.0f : 0.0f;
            cb->targetMaxNits = m_cfg.maxLumNits;
            cb->toneMapMode = static_cast<float>(m_cfg.toneMapMode);
            cb->contrast = m_cfg.contrast;
            cb->saturation = m_cfg.saturation;
            cb->highlightDesat = m_cfg.highlightDesat;
            cb->pad0 = 0.0f;
            cb->matRow0[0] = m_cfg.rgbMat[0][0]; cb->matRow0[1] = m_cfg.rgbMat[0][1]; cb->matRow0[2] = m_cfg.rgbMat[0][2]; cb->matRow0[3] = 0.0f;
            cb->matRow1[0] = m_cfg.rgbMat[1][0]; cb->matRow1[1] = m_cfg.rgbMat[1][1]; cb->matRow1[2] = m_cfg.rgbMat[1][2]; cb->matRow1[3] = 0.0f;
            cb->matRow2[0] = m_cfg.rgbMat[2][0]; cb->matRow2[1] = m_cfg.rgbMat[2][1]; cb->matRow2[2] = m_cfg.rgbMat[2][2]; cb->matRow2[3] = 0.0f;
            m_context->Unmap(m_cb.Get(), 0);
        }

        ComPtr<ID3D11RenderTargetView> oldRtv;
        ComPtr<ID3D11DepthStencilView> oldDsv;
        m_context->OMGetRenderTargets(1, &oldRtv, &oldDsv);

        ComPtr<ID3D11BlendState> oldBlend;
        FLOAT oldBlendFactor[4] = {};
        UINT oldSampleMask = 0xFFFFFFFF;
        m_context->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

        ComPtr<ID3D11DepthStencilState> oldDs;
        UINT oldStencilRef = 0;
        m_context->OMGetDepthStencilState(&oldDs, &oldStencilRef);

        ComPtr<ID3D11RasterizerState> oldRs;
        m_context->RSGetState(&oldRs);

        D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
        UINT oldNumVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        m_context->RSGetViewports(&oldNumVps, oldVps);

        ComPtr<ID3D11VertexShader> oldVs;
        ComPtr<ID3D11PixelShader> oldPs;
        m_context->VSGetShader(&oldVs, nullptr, nullptr);
        m_context->PSGetShader(&oldPs, nullptr, nullptr);

        ComPtr<ID3D11ShaderResourceView> oldSrv;
        m_context->PSGetShaderResources(0, 1, &oldSrv);

        ComPtr<ID3D11Buffer> oldCb;
        m_context->PSGetConstantBuffers(0, 1, &oldCb);

        ComPtr<ID3D11InputLayout> oldIl;
        m_context->IAGetInputLayout(&oldIl);

        D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        m_context->IAGetPrimitiveTopology(&oldTopo);

        ID3D11RenderTargetView* rtvs[1] = { m_outputRtv.Get() };
        m_context->OMSetRenderTargets(1, rtvs, nullptr);
        FLOAT zeroFactor[4] = { 0, 0, 0, 0 };
        m_context->OMSetBlendState(m_blend.Get(), zeroFactor, 0xFFFFFFFF);
        m_context->OMSetDepthStencilState(m_ds.Get(), 0);
        m_context->RSSetState(m_rs.Get());

        D3D11_VIEWPORT vp{};
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = static_cast<float>(w);
        vp.Height = static_cast<float>(h);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        m_context->RSSetViewports(1, &vp);

        m_context->IASetInputLayout(nullptr);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->VSSetShader(m_vs.Get(), nullptr, 0);
        m_context->PSSetShader(m_ps.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[1] = { srv.Get() };
        m_context->PSSetShaderResources(0, 1, srvs);
        ID3D11Buffer* cbs[1] = { m_cb.Get() };
        m_context->PSSetConstantBuffers(0, 1, cbs);

        m_context->Draw(3, 0);

        ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
        m_context->PSSetShaderResources(0, 1, nullSrv);

        ID3D11RenderTargetView* oldRtvPtr[1] = { oldRtv.Get() };
        m_context->OMSetRenderTargets(1, oldRtvPtr, oldDsv.Get());
        m_context->OMSetBlendState(oldBlend.Get(), oldBlendFactor, oldSampleMask);
        m_context->OMSetDepthStencilState(oldDs.Get(), oldStencilRef);
        m_context->RSSetState(oldRs.Get());
        m_context->RSSetViewports(oldNumVps, oldVps);
        m_context->IASetInputLayout(oldIl.Get());
        m_context->IASetPrimitiveTopology(oldTopo);
        m_context->VSSetShader(oldVs.Get(), nullptr, 0);
        m_context->PSSetShader(oldPs.Get(), nullptr, 0);
        ID3D11ShaderResourceView* restoreSrv[1] = { oldSrv.Get() };
        m_context->PSSetShaderResources(0, 1, restoreSrv);
        ID3D11Buffer* restoreCb[1] = { oldCb.Get() };
        m_context->PSSetConstantBuffers(0, 1, restoreCb);

        return true;
    }

    std::atomic<ULONG> m_refCount;
    ComPtr<IDXGIOutputDuplication> m_realDup;
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    std::wstring m_deviceName;
    std::wstring m_iniPath;
    uint64_t m_iniLastWrite = 0;

    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps;
    ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11RasterizerState> m_rs;
    ComPtr<ID3D11BlendState> m_blend;
    ComPtr<ID3D11DepthStencilState> m_ds;
    ComPtr<ID3D11Texture2D> m_outputTex;
    ComPtr<ID3D11RenderTargetView> m_outputRtv;

    UINT m_width = 0;
    UINT m_height = 0;
    float m_sdrWhiteMult = 3.0f;
    HdrConfig m_cfg;
    ULONGLONG m_lastCheckTick = 0;
    bool m_pipelineReady = false;
    bool m_loggedFormat = false;
};

// -------------------- IDXGIOutput1::DuplicateOutput VTable Hook --------------------
static HRESULT STDMETHODCALLTYPE Hooked_DuplicateOutput(
    IDXGIOutput1* self, IUnknown* pDevice, IDXGIOutputDuplication** ppOutputDuplication) {
    if (!self || !pDevice || !ppOutputDuplication) {
        return g_orig_DuplicateOutput(self, pDevice, ppOutputDuplication);
    }

    ComPtr<IDXGIOutput6> out6;
    bool isHdr = false;
    std::wstring devName;
    if (SUCCEEDED(self->QueryInterface(__uuidof(IDXGIOutput6), &out6)) && out6) {
        DXGI_OUTPUT_DESC1 desc1{};
        if (SUCCEEDED(out6->GetDesc1(&desc1))) {
            devName = desc1.DeviceName;
            isHdr = (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                     desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
            ProxyLog("DuplicateOutput intercepted on %ls: ColorSpace=%u Bits=%u isHdr=%d",
                   devName.c_str(), desc1.ColorSpace, desc1.BitsPerColor, isHdr ? 1 : 0);
        }
    }

    if (!isHdr) {
        return g_orig_DuplicateOutput(self, pDevice, ppOutputDuplication);
    }

    ComPtr<ID3D11Device> d3d11Dev;
    ComPtr<IDXGIOutput5> out5;
    if (SUCCEEDED(pDevice->QueryInterface(__uuidof(ID3D11Device), &d3d11Dev)) &&
        SUCCEEDED(self->QueryInterface(__uuidof(IDXGIOutput5), &out5)) && d3d11Dev && out5) {
        using PFN_SetThreadDpiAwarenessContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
        HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
        auto fnSetThreadDpi = hUser32 ? reinterpret_cast<PFN_SetThreadDpiAwarenessContext>(
            GetProcAddress(hUser32, "SetThreadDpiAwarenessContext")) : nullptr;
        DPI_AWARENESS_CONTEXT oldDpi = fnSetThreadDpi ? fnSetThreadDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) : nullptr;

        const DXGI_FORMAT formats[] = {
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            DXGI_FORMAT_R10G10B10A2_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM
        };
        ComPtr<IDXGIOutputDuplication> realDup;
        HRESULT hr = out5->DuplicateOutput1(pDevice, 0, ARRAYSIZE(formats), formats, &realDup);

        if (fnSetThreadDpi && oldDpi) {
            fnSetThreadDpi(oldDpi);
        }

        if (SUCCEEDED(hr) && realDup) {
            ProxyLog("DuplicateOutput1(FP16/10bit) succeeded on %ls!", devName.c_str());
            *ppOutputDuplication = new HdrToneMapDuplication(realDup.Get(), d3d11Dev.Get(), devName.c_str());
            return S_OK;
        }
        ProxyLog("DuplicateOutput1 failed hr=0x%08x, fallback to original DuplicateOutput", hr);
    }

    return g_orig_DuplicateOutput(self, pDevice, ppOutputDuplication);
}

static void EnsureDuplicateOutputHookInstalled(IUnknown* factoryUnk) {
    if (!g_isTargetProcess || g_vtableHooked || !factoryUnk) return;
    std::lock_guard<std::mutex> lk(g_hookMutex);
    if (g_vtableHooked) return;

    ComPtr<IDXGIFactory1> f1;
    if (FAILED(factoryUnk->QueryInterface(__uuidof(IDXGIFactory1), &f1)) || !f1) return;

    for (UINT ai = 0; ; ++ai) {
        ComPtr<IDXGIAdapter1> adp;
        if (f1->EnumAdapters1(ai, &adp) == DXGI_ERROR_NOT_FOUND) break;
        if (!adp) continue;
        for (UINT oi = 0; ; ++oi) {
            ComPtr<IDXGIOutput> out;
            if (adp->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND) break;
            if (!out) continue;
            ComPtr<IDXGIOutput1> out1;
            if (SUCCEEDED(out.As(&out1)) && out1) {
                void** vtbl = *reinterpret_cast<void***>(out1.Get());
                constexpr size_t kDuplicateOutputSlot = 22;
                DWORD oldProt = 0;
                if (VirtualProtect(&vtbl[kDuplicateOutputSlot], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) {
                    g_orig_DuplicateOutput = reinterpret_cast<PFN_DuplicateOutput>(vtbl[kDuplicateOutputSlot]);
                    vtbl[kDuplicateOutputSlot] = reinterpret_cast<void*>(&Hooked_DuplicateOutput);
                    DWORD dummy = 0;
                    VirtualProtect(&vtbl[kDuplicateOutputSlot], sizeof(void*), oldProt, &dummy);
                    g_vtableHooked = true;
                    ProxyLog("Hooked IDXGIOutput1::DuplicateOutput vtable slot %zu (orig=%p)", kDuplicateOutputSlot, g_orig_DuplicateOutput);
                    return;
                }
            }
        }
    }
}

// -------------------- Exported CreateDXGIFactory* wrappers --------------------
// The factory entry points are the earliest point at which we are guaranteed to
// run outside the loader lock, which is where the input forwarder has to be
// initialised (it registers a DLL notification and starts a thread).
static void InitializeModulesAfterFactoryCall() {
    if (!g_isTargetProcess) return;
    InputForwardInitialize();
}

extern "C" HRESULT WINAPI proxy_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!g_orig_CreateDXGIFactory) return E_FAIL;
    HRESULT hr = g_orig_CreateDXGIFactory(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory && g_isTargetProcess) {
        EnsureDuplicateOutputHookInstalled(reinterpret_cast<IUnknown*>(*ppFactory));
    }
    InitializeModulesAfterFactoryCall();
    return hr;
}

extern "C" HRESULT WINAPI proxy_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!g_orig_CreateDXGIFactory1) return E_FAIL;
    HRESULT hr = g_orig_CreateDXGIFactory1(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory && g_isTargetProcess) {
        EnsureDuplicateOutputHookInstalled(reinterpret_cast<IUnknown*>(*ppFactory));
    }
    InitializeModulesAfterFactoryCall();
    return hr;
}

extern "C" HRESULT WINAPI proxy_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!g_orig_CreateDXGIFactory2) return E_FAIL;
    HRESULT hr = g_orig_CreateDXGIFactory2(Flags, riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory && g_isTargetProcess) {
        EnsureDuplicateOutputHookInstalled(reinterpret_cast<IUnknown*>(*ppFactory));
    }
    InitializeModulesAfterFactoryCall();
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinst;
        DisableThreadLibraryCalls(hinst);
        EnsureRealDxgiLoaded();
    }
    return TRUE;
}
