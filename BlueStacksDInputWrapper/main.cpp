#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <vector>
#include <psapi.h>
#include <MinHook.h>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <intrin.h>
#include <iterator>
#include <string>
#include <utility>

// ========================================================================
// 1. DINPUT8 PROXY FORWARDER
// ========================================================================
typedef HRESULT(WINAPI *DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DirectInput8Create_t pOriginalDirectInput8Create = nullptr;

extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter) {
    // If we haven't loaded the real dinput8.dll yet, do it now
    if (!pOriginalDirectInput8Create) {
        char syspath[MAX_PATH] = {};
        if (GetSystemDirectoryA(syspath, MAX_PATH) == 0) {
            return E_FAIL;
        }
        strcat_s(syspath, "\\dinput8.dll"); // Points to C:\Windows\System32\dinput8.dll
        HMODULE hMod = LoadLibraryA(syspath);
        if (hMod) {
            pOriginalDirectInput8Create = (DirectInput8Create_t)GetProcAddress(hMod, "DirectInput8Create");
        }
    }
    // Forward the call to the real Windows DirectX file
    if (pOriginalDirectInput8Create) {
        return pOriginalDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
    }
    return E_FAIL;
}

// ========================================================================
// 2. BLUESTACKS FIX (CUSTOM MATCHER)
// ========================================================================
struct IndexStruct {
    void* data;          // +0x00
    uint8_t pad[12];     // +0x08
    uint32_t type;       // +0x14
};

struct ImgdState {
    IndexStruct* idxStruct; // +0x00; points at detectCtx+0x08 (index data/type)
    uint8_t* colorBuf;      // +0x08; generic attribute buffer in sibling states
    uint8_t pad1[12];
    int stride;             // +0x1C
    int compCount;          // +0x20
    int type;               // +0x24
    uint8_t normalized;     // +0x28; GL_VERTEX_ATTRIB_ARRAY_NORMALIZED
    uint8_t attribDisabled; // +0x29; set when the attribute array is disabled
    uint8_t flag;           // +0x2A; colorOnly: positions are already vertex indices
    uint8_t pad3[1];
    uint32_t cursor;        // +0x2C
    int maxVerts;           // +0x30
};

typedef uint8_t(*MatcherFn)(ImgdState*, int, short*, int, uint32_t);
MatcherFn pOriginalMatcher = nullptr;

void LogImageMarkerProbeCall(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride);

void LogImageMarkerProbeScan(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride);

void LogImageMarkerProbeMatch(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride,
    uint32_t streamIndex,
    uint32_t v0,
    uint32_t v1,
    uint32_t v2,
    const uint8_t* colorPtr);

typedef void(*MOBASkillComputeAimCoordsFn)(void*, int, int, double*, double*, char);
MOBASkillComputeAimCoordsFn pOriginalMOBASkillComputeAimCoords = nullptr;

typedef HCURSOR(WINAPI *SetCursorFn)(HCURSOR);
SetCursorFn pOriginalSetCursor = nullptr;

typedef void(__fastcall *BlueStacksApplyCursorFn)(void*);
BlueStacksApplyCursorFn pOriginalBlueStacksApplyCursor = nullptr;

void ReportHookResolutionError(const char* targetName, const char* detail);
void DebugPrint(const char* format, ...);
bool IsReadableRange(const void* address, size_t length);

typedef void*(__fastcall* ImgdGetVertexAttribStateFn)(void* detectCtx, int index);
extern ImgdGetVertexAttribStateFn pImgdGetVertexAttribState;
extern bool gImgdColorSlotFallbackEnabled;
extern bool gImgdColorMatchIgnoreAlpha;

// The triangle scan of HD-Player's Imgd color marker matcher, kept byte-for-
// byte compatible with the working runtime behavior of the original patch.
uint8_t ScanImgdMarkerColorStream(
    ImgdState* scanState,
    int mode,
    int p4,
    short* outIdx,
    uint32_t mc,
    void* callerReturnAddress) {

    if (!scanState || !outIdx) return 0;
    if (scanState->compCount != 4 || scanState->type != 0x1401) return 0;

    // The target path is RGBA as four GL_UNSIGNED_BYTE components. A zero
    // stride means tightly packed colors, so each color entry is 4 bytes.
    int stride = scanState->stride == 0 ? 4 : scanState->stride;
    uint32_t cursor = scanState->cursor;
    if (scanState->maxVerts <= 0) return 0;

    uint32_t maxVerts = static_cast<uint32_t>(scanState->maxVerts);
    if (cursor >= maxVerts) return 0;

    uint8_t* colorBuf = scanState->colorBuf;
    if (!colorBuf) return 0;

    // idxStruct points at the draw index stream when the draw is indexed.
    // The currently working runtime layout reads the index type through this
    // struct shape. Test any offset change separately before keeping it.
    void* idxData = nullptr;
    uint32_t idxType = 0;
    if (scanState->idxStruct) {
        idxData = scanState->idxStruct->data;
        idxType = scanState->idxStruct->type;
    }

    LogImageMarkerProbeCall(
        callerReturnAddress,
        scanState,
        mode,
        p4,
        mc,
        idxData,
        idxType,
        stride);
    LogImageMarkerProbeScan(
        callerReturnAddress,
        scanState,
        mode,
        p4,
        mc,
        idxData,
        idxType,
        stride);

    // mc is packed as 0xRRGGBBAA and compared byte-for-byte against the first
    // resolved vertex color in each candidate triangle.
    uint8_t t0 = (mc >> 24) & 0xFF, t1 = (mc >> 16) & 0xFF;
    uint8_t t2 = (mc >> 8) & 0xFF,  t3 = mc & 0xFF;

    // mode 5 needs overlapping candidates, so it advances one index at a time.
    // Other modes scan independent triangle triplets.
    int step = (mode == 5) ? 1 : 3;
    uint32_t endIdx = cursor;

    while (endIdx + 2 < maxVerts) {
        uint32_t v0, v1, v2;
        if (!idxData) {
            v0 = endIdx; v1 = endIdx + 1; v2 = endIdx + 2;
        } else if (idxType == 0x1401) {
            v0 = ((uint8_t*)idxData)[endIdx]; v1 = ((uint8_t*)idxData)[endIdx+1]; v2 = ((uint8_t*)idxData)[endIdx+2];
        } else if (idxType == 0x1403) {
            v0 = ((uint16_t*)idxData)[endIdx]; v1 = ((uint16_t*)idxData)[endIdx+1]; v2 = ((uint16_t*)idxData)[endIdx+2];
        } else if (idxType == 0x1405) {
            v0 = ((uint32_t*)idxData)[endIdx]; v1 = ((uint32_t*)idxData)[endIdx+1]; v2 = ((uint32_t*)idxData)[endIdx+2];
        } else {
            v0 = endIdx; v1 = endIdx + 1; v2 = endIdx + 2;
        }

        // This filter is part of the working patch behavior. The original
        // Ghidra function did not show this check, but removing it broke the
        // practical fix by allowing degenerate triangles to match.
        if (v0 == v1 || v1 == v2 || v0 == v2) {
            endIdx += step;
            continue;
        }

        // Only v0's color is the marker key. outIdx below still returns the
        // stream positions, not the resolved vertex ids, because the caller
        // expects texture-coordinate/index positions.
        uint8_t* cPtr = colorBuf + (v0 * stride);
        bool colorMatches = cPtr[0] == t0 && cPtr[1] == t1 && cPtr[2] == t2 &&
                            (gImgdColorMatchIgnoreAlpha || cPtr[3] == t3);
        if (colorMatches) {
            LogImageMarkerProbeMatch(
                callerReturnAddress,
                scanState,
                mode,
                p4,
                mc,
                idxData,
                idxType,
                stride,
                endIdx,
                v0,
                v1,
                v2,
                cPtr);
            outIdx[0] = endIdx; outIdx[1] = endIdx + 1; outIdx[2] = endIdx + 2;
            // Advance past the matched triplet so repeated calls do not return
            // the same marker forever.
            scanState->cursor = endIdx + 3;
            return 1;
        }
        endIdx += step;
    }
    return 0;
}

// Replacement for HD-Player's Imgd color marker matcher.
uint8_t CustomMatcherImpl(ImgdState* state, int mode, short* outIdx, int p4, uint32_t mc, void* callerReturnAddress) {
    // Low-risk safety guards. Do not add the Ghidra-only flag/mode guards here
    // without testing; those changed behavior in a way that broke detection.
    if (!state || !outIdx) return 0;

    uint8_t result = ScanImgdMarkerColorStream(state, mode, p4, outIdx, mc, callerReturnAddress);
    if (result) return result;

    // Fallback: the marker color was not in attribute slot 3. The game's
    // sprite batches carry per-vertex tint colors in a different slot (Brawl
    // Stars uses slot 2 with a 24-byte interleaved layout), so retry the same
    // triangle scan on the other color streams of the same draw call. States
    // built here come from the engine's own cached-attribute path, and every
    // state of this detect context shares this draw call's index stream and
    // vertex count, so the returned positions stay valid for the caller.
    if (!gImgdColorSlotFallbackEnabled || !pImgdGetVertexAttribState) return 0;
    if (!state->idxStruct) return 0;

    void* detectCtx =
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(state->idxStruct) - 8);
    if (!IsReadableRange(detectCtx, 0x58)) return 0;

    for (int slot = 0; slot < 8; ++slot) {
        if (slot == 3) continue;

        void* altStatePtr = pImgdGetVertexAttribState(detectCtx, slot);
        if (!altStatePtr || altStatePtr == reinterpret_cast<void*>(state)) continue;

        ImgdState altState = {};
        if (!IsReadableRange(altStatePtr, sizeof(ImgdState))) continue;
        altState = *static_cast<ImgdState*>(altStatePtr);
        if (altState.attribDisabled || !altState.colorBuf) continue;
        if (altState.compCount != 4 || altState.type != 0x1401) continue;
        if (altState.maxVerts != state->maxVerts) continue;
        if (altState.stride < 4 || altState.stride > 256) continue;
        if (!IsReadableRange(altState.colorBuf, 4)) continue;

        uint8_t altResult = ScanImgdMarkerColorStream(
            static_cast<ImgdState*>(altStatePtr),
            mode,
            p4,
            outIdx,
            mc,
            callerReturnAddress);
        if (altResult) {
            DebugPrint(
                "IMGD marker color 0x%08X found in attrib slot %d (slot 3 miss)\n",
                mc,
                slot);
            return altResult;
        }
    }

    return 0;
}

uint8_t CustomMatcher(ImgdState* state, int mode, short* outIdx, int p4, uint32_t mc) {
    __try {
        return CustomMatcherImpl(state, mode, outIdx, p4, mc, _ReturnAddress());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("Imgd_FindColorMarkerTriangle", "The hook hit an exception while reading the updated runtime layout.");
        return 0;
    }
}

// ========================================================================
// 3. BRAWL STARS MOBASKILL AIM COMPENSATION
// ========================================================================
// BlueStacks 5.22.286.1003 / 11.4.2026 (HD-Player.exe, imagebase 0x140000000):
//   ImapMOBASkillComputeAimCoords    = VA 0x14046B8B0 (RVA 0x46B8B0)
//   BlueStacksApplyCursorStyle       = VA 0x1401024F0 (RVA 0x1024F0)
constexpr uintptr_t kMOBASkillComputeAimCoordsRva = 0x46B8B0;
constexpr uintptr_t kMOBASkillKeyEventRva = 0xD9EF90;
constexpr uintptr_t kMOBASkillTickRva = 0xDA0130;
constexpr uintptr_t kImapBindingsHeldRva = 0x456CE0;
constexpr uintptr_t kInputMapperStatePtrRva = 0x1F35308;
constexpr unsigned int kImapSpace = 20;
constexpr unsigned int kImapRightButton = 132;
constexpr unsigned int kImapKeyDown = 1;
constexpr unsigned int kImapKeyUp = 2;
constexpr ULONGLONG kDefaultMOBASkillRechargeDelayMs = 50;

using MOBASkillKeyEventFn = int (*)(void*, unsigned int, unsigned int);
struct ImapBinding {
    const unsigned int* begin;
    const unsigned int* end;
    const unsigned int* capacity;
};

struct ImapBindings {
    const ImapBinding* begin;
    const ImapBinding* end;
};

using ImapBindingsHeldFn = char (*)(const ImapBindings*);
MOBASkillKeyEventFn pOriginalMOBASkillKeyEvent = nullptr;
void (*pOriginalMOBASkillTick)(void*) = nullptr;
ImapBindingsHeldFn pOriginalImapBindingsHeld = nullptr;
const uint8_t* const* gInputMapperStatePtr = nullptr;
std::atomic<void*> gCenteredMOBASkill = nullptr;
std::atomic<void*> gPendingMOBASkillRecharge = nullptr;
std::atomic<ULONGLONG> gMOBASkillRechargeDelayMs = kDefaultMOBASkillRechargeDelayMs;
std::atomic<ULONGLONG> gMOBASkillRechargeDue = 0;
thread_local const ImapBindings* gReleasedSkillBindings = nullptr;

const ImapBindings* GetSpaceChargeBindings(const void* runtime) {
    // Native KeyActivate contains two vectors of input IDs, primary and _alt1.
    const auto* config = *reinterpret_cast<const uint8_t* const*>(
        static_cast<const uint8_t*>(runtime) + 0xF8);
    if (!config) return nullptr;
    const auto* activate = reinterpret_cast<const ImapBindings*>(config + 0x168);
    const auto* bindings = activate->begin;
    if (bindings && activate->end == bindings + 2
        && bindings[0].begin && bindings[0].end == bindings[0].begin + 1
        && *bindings[0].begin == kImapRightButton
        && bindings[1].begin && bindings[1].end == bindings[1].begin + 1
        && *bindings[1].begin == kImapSpace) {
        return activate;
    }
    return nullptr;
}

char CustomImapBindingsHeld(const ImapBindings* bindings) {
    if (gReleasedSkillBindings && bindings == gReleasedSkillBindings) return 0;
    return pOriginalImapBindingsHeld(bindings);
}
constexpr uintptr_t kBlueStacksApplyCursorRva = 0x1024F0;
constexpr double kMOBASkillScreenPercentMax = 100.0;
// Lateral aim bias is calibrated at this aim-vector length (screen percent).
// Shorter and longer aim vectors scale the bias so the angular correction stays
// roughly constant instead of shrinking as the aim line grows.
constexpr double kMOBASkillAimBiasMaxLengthScale = 4.0;
double gMOBASkillAimBiasReferenceLengthPercent = 15.0;
constexpr double kMOBASkillDefaultSouthReachScale = 1.46;
double gMOBASkillSouthReachScale = kMOBASkillDefaultSouthReachScale;
constexpr double kMOBASkillDefaultNorthDiagonalCorrectionDegrees = 2.0;
double gMOBASkillNorthDiagonalCorrectionDegrees = kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
constexpr double kMOBASkillDefaultHorizontalCorrectionDegrees = 1.4;
double gMOBASkillHorizontalCorrectionDegrees = kMOBASkillDefaultHorizontalCorrectionDegrees;






constexpr double kMOBASkillDefaultShortAimNorthScale = 1.55;
double gMOBASkillShortAimNorthScale = kMOBASkillDefaultShortAimNorthScale;
constexpr double kMOBASkillDefaultShortAimSouthScale = 1.1;
double gMOBASkillShortAimSouthScale = kMOBASkillDefaultShortAimSouthScale;
constexpr double kMOBASkillDefaultShortAimNorthFadeEnd = 9.0;
double gMOBASkillShortAimNorthFadeEnd = kMOBASkillDefaultShortAimNorthFadeEnd;
constexpr double kMOBASkillDefaultShortAimSouthFadeEnd = 5.0;
double gMOBASkillShortAimSouthFadeEnd = kMOBASkillDefaultShortAimSouthFadeEnd;

double gMOBASkillEdgeThresholdPercent = 35.0;
double gMOBASkillMaxAimXBiasPercent = 1.5;
DWORD gMOBASkillLastDebugPrintTick = 0;
double gMOBASkillLeftEdgeXPercent = 11.2;
double gMOBASkillRightEdgeXPercent = 88.8;
bool gMOBASkillDebugOutputEnabled = true;
bool gImgdMatchDebugOutputEnabled = false;
int gImgdMinTextureSize = 64;
int gImgdDetectThrottleMs = 50;
HMODULE gHdPlayerModuleBase = nullptr;
bool gDebugConsoleEnabled = true;
bool gDebugConsoleAttached = false;
bool gHookResolutionErrorShown = false;
bool gCustomCursorEnabled = true;
bool gImageMarkerProbeEnabled = false;
uint32_t gImageMarkerProbeColor = 0x48E03400;
std::string gCustomCursorMousePath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline.ani)";
std::string gCustomCursorMobaPath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline.ani)";
std::string gCustomCursorMobaRightPath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline_ONon.ani)";
std::string gCustomCursorBlankPath;
std::string gImageMarkerProbeLogPath;
HCURSOR gCustomCursorMouseHandle = nullptr;
HCURSOR gCustomCursorMobaHandle = nullptr;
HCURSOR gCustomCursorMobaRightHandle = nullptr;
HCURSOR gCustomCursorBlankHandle = nullptr;
CRITICAL_SECTION gCustomCursorLock = {};
bool gCustomCursorLockInitialized = false;
LONG gActiveBlueStacksCursorRole = 0;
LONG gImageMarkerProbeCallLogCount = 0;
LONG gImageMarkerProbeMatchLogCount = 0;
DWORD gImageMarkerProbeLastCallLogTick = 0;

enum BlueStacksCursorRole {
    kBlueStacksCursorRoleMouse = 0,
    kBlueStacksCursorRoleMoba = 1,
    kBlueStacksCursorRoleMobaRight = 2,
    kBlueStacksCursorRoleBlank = 3,
};

HMODULE gWrapperModuleHandle = nullptr;
constexpr bool kStartupDiagnosticsEnabled = false;

void AppendStartupLogLine(const char* message) {
    if (!kStartupDiagnosticsEnabled) return;
    if (!message || message[0] == '\0') return;

    char path[MAX_PATH] = {};
    DWORD pathLength = GetTempPathA(MAX_PATH, path);
    if (pathLength == 0 || pathLength >= MAX_PATH) return;
    if (strcat_s(path, "bluestacks-dinput8-wrapper.log") != 0) return;

    HANDLE file = CreateFileA(
        path,
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME now = {};
    GetLocalTime(&now);

    char line[1536] = {};
    int count = sprintf_s(
        line,
        "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu %s",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds,
        GetCurrentProcessId(),
        GetCurrentThreadId(),
        message);

    if (count > 0) {
        size_t used = strnlen_s(line, sizeof(line));
        if (used == 0 || line[used - 1] != '\n') {
            strcat_s(line, "\r\n");
            used = strnlen_s(line, sizeof(line));
        }

        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(used), &written, nullptr);
    }

    CloseHandle(file);
}

double ClampDouble(double value, double minValue, double maxValue) {
    if (value < minValue) return minValue;
    if (value > maxValue) return maxValue;
    return value;
}

void DebugPrint(const char* format, ...) {
    char buf[1024] = {};
    va_list args;
    va_start(args, format);
    vsprintf_s(buf, format, args);
    va_end(args);

    if (gDebugConsoleAttached) {
        printf("%s", buf);
    }
    AppendStartupLogLine(buf);
    OutputDebugStringA(buf);
}

void SetupDebugConsole() {
    if (gDebugConsoleAttached) return;
    if (!AllocConsole()) return;

    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    SetConsoleTitleA("BlueStacks dinput8 hook debug");
    gDebugConsoleAttached = true;
    DebugPrint("BlueStacks dinput8 hook debug console attached\n");
}

void UpdateDebugConsoleVisibility() {
    if (gDebugConsoleEnabled) {
        SetupDebugConsole();
    } else if (gDebugConsoleAttached) {
        DebugPrint("BlueStacks dinput8 hook debug console detached\n");
        FreeConsole();
        gDebugConsoleAttached = false;
    }
}

std::wstring StringToWide(const std::string& text) {
    if (text.empty()) return {};

    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length == 0) {
        codePage = CP_ACP;
        flags = 0;
        length = MultiByteToWideChar(codePage, flags, text.c_str(), -1, nullptr, 0);
    }
    if (length == 0) return {};

    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(codePage, flags, text.c_str(), -1, wide.data(), length);
    wide.resize(static_cast<size_t>(length - 1));
    return wide;
}

bool HasCursorFileExtension(const std::string& path) {
    size_t dotPos = path.find_last_of('.');
    if (dotPos == std::string::npos) return false;

    std::string ext = path.substr(dotPos);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".cur" || ext == ".ani";
}

void DestroyCursorHandle(HCURSOR* handle) {
    if (*handle) {
        DestroyCursor(*handle);
        *handle = nullptr;
    }
}

void DestroyCustomCursorsLocked() {
    DestroyCursorHandle(&gCustomCursorMouseHandle);
    DestroyCursorHandle(&gCustomCursorMobaHandle);
    DestroyCursorHandle(&gCustomCursorMobaRightHandle);
    DestroyCursorHandle(&gCustomCursorBlankHandle);
}

HCURSOR LoadCustomCursorFile(const std::string& path, const char* roleName) {
    if (path.empty()) return nullptr;

    if (!HasCursorFileExtension(path)) {
        DebugPrint(
            "Custom cursor %s: unsupported file extension for %s; use .cur or .ani\n",
            roleName,
            path.c_str());
        return nullptr;
    }

    std::wstring widePath = StringToWide(path);
    HCURSOR handle = nullptr;
    if (!widePath.empty()) {
        handle = static_cast<HCURSOR>(LoadImageW(
            nullptr,
            widePath.c_str(),
            IMAGE_CURSOR,
            0,
            0,
            LR_LOADFROMFILE | LR_DEFAULTSIZE));
    }

    if (handle) {
        DebugPrint("Custom cursor %s loaded: %s\n", roleName, path.c_str());
    } else {
        DebugPrint(
            "Custom cursor %s: failed to load %s, GetLastError=%lu\n",
            roleName,
            path.c_str(),
            static_cast<unsigned long>(GetLastError()));
    }
    return handle;
}

void ReloadCustomCursors() {
    if (!gCustomCursorLockInitialized) return;

    EnterCriticalSection(&gCustomCursorLock);
    DestroyCustomCursorsLocked();

    if (gCustomCursorEnabled) {
        gCustomCursorMouseHandle = LoadCustomCursorFile(gCustomCursorMousePath, "mouse");
        gCustomCursorMobaHandle = LoadCustomCursorFile(gCustomCursorMobaPath, "moba");
        gCustomCursorMobaRightHandle = LoadCustomCursorFile(gCustomCursorMobaRightPath, "moba_right");
        gCustomCursorBlankHandle = LoadCustomCursorFile(gCustomCursorBlankPath, "blank");
    }

    LeaveCriticalSection(&gCustomCursorLock);
}

HCURSOR GetCustomCursorForRoleLocked(LONG role) {
    HCURSOR roleHandle = nullptr;
    switch (role) {
        case kBlueStacksCursorRoleMoba:
            roleHandle = gCustomCursorMobaHandle;
            break;
        case kBlueStacksCursorRoleMobaRight:
            roleHandle = gCustomCursorMobaRightHandle;
            break;
        case kBlueStacksCursorRoleBlank:
            roleHandle = gCustomCursorBlankHandle;
            break;
        case kBlueStacksCursorRoleMouse:
        default:
            roleHandle = gCustomCursorMouseHandle;
            break;
    }

    return roleHandle;
}

std::string ReadBlueStacksStdString(void* stringObj) {
    if (!stringObj) return {};

    auto* bytes = reinterpret_cast<uint8_t*>(stringObj);
    size_t length = *reinterpret_cast<size_t*>(bytes + 0x10);
    size_t capacity = *reinterpret_cast<size_t*>(bytes + 0x18);
    const char* data = capacity >= 0x10
        ? *reinterpret_cast<const char**>(bytes)
        : reinterpret_cast<const char*>(bytes);

    if (!data || length > 4096) return {};
    return std::string(data, length);
}

LONG IdentifyBlueStacksCursorRole(const std::string& style) {
    if (style == "moba") return kBlueStacksCursorRoleMoba;
    if (style == "moba_right") return kBlueStacksCursorRoleMobaRight;
    if (style == "blank") return kBlueStacksCursorRoleBlank;
    return kBlueStacksCursorRoleMouse;
}

void __fastcall CustomBlueStacksApplyCursor(void* styleStringObj) {
    std::string style = ReadBlueStacksStdString(styleStringObj);
    LONG role = IdentifyBlueStacksCursorRole(style);
    InterlockedExchange(&gActiveBlueStacksCursorRole, role);

    if (pOriginalBlueStacksApplyCursor) {
        pOriginalBlueStacksApplyCursor(styleStringObj);
    }
}

HCURSOR WINAPI CustomSetCursor(HCURSOR cursor) {
    if (!pOriginalSetCursor) {
        return cursor;
    }

    HCURSOR cursorToSet = cursor;
    if (cursor && gCustomCursorLockInitialized) {
        EnterCriticalSection(&gCustomCursorLock);
        HCURSOR customCursor = gCustomCursorEnabled
            ? GetCustomCursorForRoleLocked(InterlockedCompareExchange(&gActiveBlueStacksCursorRole, 0, 0))
            : nullptr;
        if (customCursor) {
            cursorToSet = customCursor;
        }
        HCURSOR previous = pOriginalSetCursor(cursorToSet);
        LeaveCriticalSection(&gCustomCursorLock);
        return previous;
    }

    return pOriginalSetCursor(cursorToSet);
}

void ReportHookResolutionError(const char* targetName, const char* detail) {
    char buf[512] = {};
    sprintf_s(
        buf,
        "BlueStacks dinput8 hook: %s. %s\n"
        "The affected wrapper feature will be disabled to avoid crashing BlueStacks.",
        targetName,
        detail ? detail : "");
    DebugPrint("%s\n", buf);

    if (!gHookResolutionErrorShown) {
        gHookResolutionErrorShown = true;
        MessageBoxA(
            nullptr,
            buf,
            "BlueStacks wrapper offset mismatch",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
}

double SmoothStep(double start, double end, double x)
{
    // Guard degenerate ramps so a misconfigured Start/Full/End pair cannot
    // produce a division by zero.
    if (end <= start) {
        return x >= end ? 1.0 : 0.0;
    }

    double t = std::clamp((x - start) / (end - start), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Hook for HD-Player's ImapMOBASkillComputeAimCoords. The original function
// computes the virtual skill-stick endpoint from mouse coordinates. After the
// original math runs, apply directional reach, north diagonal rotation,
// short-aim extension, and horizontal edge compensation.
void CustomMOBASkillComputeAimCoordsImpl(
    void* skillRuntime,
    int mouseX,
    int mouseY,
    double* outAimX,
    double* outAimY,
    char clampToDeadzone) {

    if (pOriginalMOBASkillComputeAimCoords) {
        pOriginalMOBASkillComputeAimCoords(skillRuntime, mouseX, mouseY, outAimX, outAimY, clampToDeadzone);
    }

    if (!skillRuntime || !outAimX) return;

    double originalAimX = *outAimX;
    double originalAimY = outAimY ? *outAimY : 0.0;
    double originXPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xC8);
    double originYPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xD0);
    if (gCenteredMOBASkill.load() == skillRuntime && GetSpaceChargeBindings(skillRuntime)) {
        *outAimX = originXPercent;
        if (outAimY) *outAimY = originYPercent;
        return;
    }
    double aimDeltaXPercent = originalAimX - originXPercent;
    double aimDeltaYPercent = originalAimY - originYPercent;
    double aimLengthPercent = std::sqrt(
        aimDeltaXPercent * aimDeltaXPercent + aimDeltaYPercent * aimDeltaYPercent);
    double aimLengthScale = ClampDouble(
        aimLengthPercent / gMOBASkillAimBiasReferenceLengthPercent,
        0.0,
        kMOBASkillAimBiasMaxLengthScale);

    // skillRuntime +0xD8 is the current character/control X position
    // in screen percent. The compute function already uses it as the mouse
    // delta center, so this is the safest edge-distance signal available here.
    double characterXPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xD8);
    double characterYPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xE0);

    if (characterXPercent < 0.0 || characterXPercent > kMOBASkillScreenPercentMax) return;	

    // forward-positive delta (up/forward = +)    
    double aimDeltaYForward = -aimDeltaYPercent;

    // 0 = straight forward, 90 = horizontal, 180 = straight down
    // double aimAzimuthDeg = std::atan2(std::fabs(aimDeltaXPercent), aimDeltaYForward)
    //   * (180.0 / 3.14159265358979323846);

    // or signed (-180..180), if you want left/right in the value:
     double aimAzimuthDeg = std::atan2(aimDeltaXPercent, aimDeltaYForward) * (180.0 / 3.14159265358979323846);
     double azimuth = std::abs(aimAzimuthDeg); 
      const double southWeight = SmoothStep(0.0, 180.0, azimuth);
      const double northShortBonus = (gMOBASkillShortAimNorthScale - 1.0)
          * (1.0 - SmoothStep(0.0, gMOBASkillShortAimNorthFadeEnd, aimLengthPercent));
      // A squared remaining fraction makes the south boost taper earlier.
      // The resulting reach stays monotonic across the supported scale range.
      const double southFadeRemaining = gMOBASkillShortAimSouthFadeEnd > 0.0
          ? std::clamp(1.0 - aimLengthPercent / gMOBASkillShortAimSouthFadeEnd, 0.0, 1.0)
          : 0.0;
      const double southShortBonus = (gMOBASkillShortAimSouthScale - 1.0)
          * southFadeRemaining * southFadeRemaining;
      const double shortScale = 1.0 + std::lerp(northShortBonus, southShortBonus, southWeight);
      if (outAimY) {
          // Scale the original displacement from the stick origin on both axes.
          const double reachScale = std::lerp(1.0, gMOBASkillSouthReachScale, southWeight);
          double correctedDeltaX = aimDeltaXPercent;
          double correctedDeltaY = aimDeltaYPercent;
          constexpr double radiansPerDegree = 3.14159265358979323846 / 180.0;
          const double diagonalWeight = azimuth < 90.0
              ? std::sin(2.0 * azimuth * radiansPerDegree) : 0.0;
          const double horizontalWeight = 1.0 - SmoothStep(0.0, 45.0, std::abs(azimuth - 90.0));
          const double rotationDegrees = diagonalWeight * gMOBASkillNorthDiagonalCorrectionDegrees
              + horizontalWeight * gMOBASkillHorizontalCorrectionDegrees;
          if (rotationDegrees != 0.0) {
              const double side = std::copysign(1.0, aimDeltaXPercent);
              const double rotation = side * rotationDegrees * radiansPerDegree;
              const double cosRotation = std::cos(rotation);
              const double sinRotation = std::sin(rotation);
              correctedDeltaX = aimDeltaXPercent * cosRotation - aimDeltaYPercent * sinRotation;
              correctedDeltaY = aimDeltaXPercent * sinRotation + aimDeltaYPercent * cosRotation;
          }
          *outAimX += correctedDeltaX * (reachScale * shortScale) - aimDeltaXPercent;
          *outAimY += correctedDeltaY * (reachScale * shortScale) - aimDeltaYPercent;
      }
          

    double xBias = 0.0;
    double closeness = 0.0;
    double leftEdgeEnd = gMOBASkillLeftEdgeXPercent + gMOBASkillEdgeThresholdPercent;
    double rightEdgeStart = gMOBASkillRightEdgeXPercent - gMOBASkillEdgeThresholdPercent;

    if (characterXPercent < leftEdgeEnd) {
        closeness = (leftEdgeEnd - characterXPercent) /
            gMOBASkillEdgeThresholdPercent;
        closeness = ClampDouble(closeness, 0.0, 1.0);
        xBias = -(closeness * gMOBASkillMaxAimXBiasPercent);
    } else if (characterXPercent > rightEdgeStart) {
        closeness = (characterXPercent - rightEdgeStart) /
            gMOBASkillEdgeThresholdPercent;
        closeness = ClampDouble(closeness, 0.0, 1.0);
        xBias = closeness * gMOBASkillMaxAimXBiasPercent;
    }

    if (xBias != 0.0) {

        // reversed For Downward Aim
        if (aimDeltaYPercent > 0.0) {
            xBias = -xBias;
        }

        // Scale the lateral offset by the aim-vector length. A fixed percent
        // offset rotates the aim less and less as the aim line grows, which
        // makes edge compensation feel weaker on long aims. Multiplying by
        // length/referenceLength keeps the angular correction stable, and the
        // scale caps the offset for pathologically long aim vectors.
        xBias *= aimLengthScale;

        // Do not clamp the aim endpoint to 0..100. The original function can
        // intentionally return values outside screen percent bounds for long
        // aim vectors, and clamping here changes the shot direction.
        *outAimX = *outAimX + xBias;
    }

    DWORD now = GetTickCount64();
    if (gMOBASkillDebugOutputEnabled && now - gMOBASkillLastDebugPrintTick >= 100) {
        gMOBASkillLastDebugPrintTick = now;
        DebugPrint( 
             "MOBASkill pos=(%.2f, %.2f) origin=(%.2f, %.2f) aimDelta=(%.2f, %.2f) edgeZones = (% .2f.. % .2f, % .2f.. % .2f) aim = (% .2f, % .2f)->(% .2f, % .2f) xBias = % .2f aimLen = % .2f lengthScale = % .2f azimuthDeg = % .2f shortScale = %.2f\n\n",
            characterXPercent,
            characterYPercent,
            originXPercent,
            originYPercent,
            aimDeltaXPercent,
            aimDeltaYPercent,
            gMOBASkillLeftEdgeXPercent,
            leftEdgeEnd,
            rightEdgeStart,
            gMOBASkillRightEdgeXPercent,
            originalAimX,
            originalAimY,
            outAimX ? *outAimX : 0.0,
            outAimY ? *outAimY : 0.0,            
            xBias,
            aimLengthPercent,
            aimLengthScale,
            aimAzimuthDeg,
            shortScale);
    }
}

void CustomMOBASkillComputeAimCoords(
    void* skillRuntime,
    int mouseX,
    int mouseY,
    double* outAimX,
    double* outAimY,
    char clampToDeadzone) {

    __try {
        CustomMOBASkillComputeAimCoordsImpl(skillRuntime, mouseX, mouseY, outAimX, outAimY, clampToDeadzone);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("ImapRtMOBASkill_computeAimCoords", "The hook hit an exception while handling the updated runtime layout.");
    }
}

void TryRechargeMOBASkill(void* runtime) {
    if (gPendingMOBASkillRecharge.load() != runtime) return;

    __try {
        const auto state = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(runtime) + 0x130);
        if (state != 0) return;

        // Start the delay after BlueStacks sends touch-up. The input mapper
        // ticks enabled controls even while their skill is idle.
        const auto delay = gMOBASkillRechargeDelayMs.load();
        const auto now = GetTickCount64();
        auto due = gMOBASkillRechargeDue.load();
        if (!due && delay) {
            gMOBASkillRechargeDue.compare_exchange_strong(due, now + delay);
            return;
        }
        if (now < due) return;

        void* pendingRuntime = runtime;
        if (!gPendingMOBASkillRecharge.compare_exchange_strong(pendingRuntime, nullptr)) return;
        const auto* activate = GetSpaceChargeBindings(runtime);
        if (!activate) return;
        const ImapBindings spaceOnly{activate->begin + 1, activate->end};
        const ImapBindings rightButtonOnly{activate->begin, activate->begin + 1};
        if (pOriginalImapBindingsHeld(&spaceOnly) && !pOriginalImapBindingsHeld(&rightButtonOnly)) {
            gCenteredMOBASkill.store(runtime);
            pOriginalMOBASkillKeyEvent(runtime, kImapKeyDown, kImapSpace);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill charge input", "Could not start the next charge.");
    }
}

void CustomMOBASkillTick(void* runtime) {
    pOriginalMOBASkillTick(runtime);
    TryRechargeMOBASkill(runtime);
}

int CustomMOBASkillKeyEvent(void* runtime, unsigned int eventType, unsigned int key) {
    bool startAiming = false;
    const ImapBindings* releasedBindings = nullptr;
    __try {
        const auto* activate = (key == kImapSpace || key == kImapRightButton)
            ? GetSpaceChargeBindings(runtime) : nullptr;
        if (activate && key == kImapRightButton && eventType == kImapKeyUp
            && pOriginalImapBindingsHeld) {
            const ImapBindings spaceOnly{activate->begin + 1, activate->end};
            if (pOriginalImapBindingsHeld(&spaceOnly)) {
                releasedBindings = activate;
                const auto state = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(runtime) + 0x130);
                if (pOriginalMOBASkillTick && (state == 1 || state == 2)) {
                    gMOBASkillRechargeDue.store(0);
                    gPendingMOBASkillRecharge.store(runtime);
                }
            }
        } else if (activate && key == kImapSpace && gPendingMOBASkillRecharge.load() == runtime) {
            if (eventType == kImapKeyUp) {
                void* pendingRuntime = runtime;
                gPendingMOBASkillRecharge.compare_exchange_strong(pendingRuntime, nullptr);
            }
            return 0;
        } else if (activate && eventType != kImapKeyUp) {
            const auto state = *reinterpret_cast<int*>(static_cast<uint8_t*>(runtime) + 0x130);
            if (key == kImapSpace && (state == 0 || state == 3)) {
                gCenteredMOBASkill.store(runtime);
            } else if (key == kImapRightButton) {
                void* pendingRuntime = runtime;
                gPendingMOBASkillRecharge.compare_exchange_strong(pendingRuntime, nullptr);
                void* centeredRuntime = runtime;
                startAiming = gCenteredMOBASkill.compare_exchange_strong(centeredRuntime, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill charge input", "Could not read the skill binding.");
    }

    // BlueStacks normally keeps the skill held as long as either binding is down.
    // Let its ordinary button-up code finish this touch even if Space remains down.
    const auto* previousReleasedBindings = gReleasedSkillBindings;
    int result;
    __try {
        if (releasedBindings) gReleasedSkillBindings = releasedBindings;
        result = pOriginalMOBASkillKeyEvent(runtime, eventType, key);
    } __finally {
        gReleasedSkillBindings = previousReleasedBindings;
    }
    if (releasedBindings) TryRechargeMOBASkill(runtime);
    if (!startAiming) return result;

    __try {
        auto* skill = static_cast<uint8_t*>(runtime);
        auto& state = *reinterpret_cast<int*>(skill + 0x130);
        const auto* mapper = *gInputMapperStatePtr;
        if (mapper && (state == 1 || state == 2)) {
            // Refresh the target on the click itself, even if the mouse is stationary.
            CustomMOBASkillComputeAimCoords(
                runtime,
                *reinterpret_cast<const int*>(mapper + 0x50),
                *reinterpret_cast<const int*>(mapper + 0x54),
                reinterpret_cast<double*>(skill + 0x138),
                reinterpret_cast<double*>(skill + 0x140),
                0);
            // State 2 waits for mouse movement. State 1 advances toward the new target.
            state = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill charge input", "Could not refresh the aim target.");
    }
    return result;
}

uintptr_t FindPattern(HMODULE hMod, const std::vector<int>& pattern) {
    if (!hMod || pattern.empty()) return 0;

    MODULEINFO info = {0};
    if (!GetModuleInformation(GetCurrentProcess(), hMod, &info, sizeof(info))) return 0;

    uint8_t* base = (uint8_t*)info.lpBaseOfDll;
    DWORD size = info.SizeOfImage;
    if (!base || size < pattern.size()) return 0;

    DWORD lastStart = size - static_cast<DWORD>(pattern.size());
    for (DWORD i = 0; i <= lastStart; i++) {
        bool found = true;
        for (size_t j = 0; j < pattern.size(); j++) {
            if (pattern[j] != -1 && base[i + j] != pattern[j]) {
                found = false; break;
            }
        }
        if (found) return (uintptr_t)(base + i);
    }
    return 0;
}

bool IsRvaInsideModule(HMODULE hMod, uintptr_t rva);

uintptr_t ResolveFunction(HMODULE hMod, const std::vector<int>& pattern, uintptr_t fallbackRva) {
    uintptr_t found = FindPattern(hMod, pattern);
    if (found) return found;
    DebugPrint("Signature resolution failed; fallback RVA 0x%p inside module=%d\n",
        reinterpret_cast<void*>(fallbackRva),
        static_cast<int>(IsRvaInsideModule(hMod, fallbackRva)));
    return 0;
}

bool IsRvaInsideModule(HMODULE hMod, uintptr_t rva) {
    if (!hMod) return false;

    MODULEINFO info = {0};
    if (!GetModuleInformation(GetCurrentProcess(), hMod, &info, sizeof(info))) return false;

    return info.lpBaseOfDll && rva < info.SizeOfImage;
}

// ========================================================================
// 4. LIVE KMM CFG RELOAD
// ========================================================================
// BlueStacks 5.22.286.1003 / 11.4.2026 (HD-Player.exe, imagebase 0x140000000):
//   Kmm_setSchemeByName                   = VA 0x1404A89B0 (RVA 0x4A89B0)
//   Kmm_loadPackageCfgForPackage          = VA 0x1404A1340 (RVA 0x4A1340)
//   Kmm_setActiveCfg                      = VA 0x1404A85F0 (RVA 0x4A85F0)
//   Kmm_destroyCfg                        = VA 0x140499D50 (RVA 0x499D50)
//   Qt_invokeQObjectMethodWithQVariantArgs = VA 0x1400340E0 (RVA 0x340E0)
//   g_QVariant_metaTypeInterface (.data)  = VA 0x141ECC2E0 (RVA 0x1ECC2E0)
//   g_kmm_state (.data)                   = VA 0x141F35570 (RVA 0x1F35570)
constexpr uintptr_t kKmmSetSchemeByNameRva = 0x4A89B0;
constexpr uintptr_t kKmmLoadPackageCfgRva = 0x4A1340;
constexpr uintptr_t kKmmSetActiveCfgRva = 0x4A85F0;
constexpr uintptr_t kKmmDestroyCfgRva = 0x499D50;
constexpr uintptr_t kQtInvokeQVariantMethodRva = 0x340E0;
constexpr uintptr_t kQVariantMetaTypeInterfaceRva = 0x1ECC2E0;
constexpr uintptr_t kKmmGlobalStatePtrRva = 0x1F35570;
constexpr const char* kBrawlStarsPackageName = "com.supercell.brawlstars";
constexpr const char* kQStringDtorSymbol = "??1QString@@QEAA@XZ";
constexpr const char* kQStringFromStdStringSymbol = "?fromStdString@QString@@SA?AV1@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z";
constexpr const char* kQVariantDtorSymbol = "??1QVariant@@QEAA@XZ";
constexpr const char* kQVariantFromQStringSymbol = "??0QVariant@@QEAA@AEBVQString@@@Z";
using KmmSetSchemeByNameFn = unsigned int (*)(const std::string*);
using KmmLoadPackageCfgFn = void* (*)(void*, const std::string*);
using KmmSetActiveCfgFn = __int64 (*)(void*, char);
using KmmDestroyCfgFn = void (*)(void*);
using QStringFromStdStringFn = void* (*)(void*, const std::string*);
using QStringDtorFn = void (*)(void*);
using QVariantFromQStringFn = void* (*)(void*, const void*);
using QVariantDtorFn = void (*)(void*);
using QtInvokeQVariantMethodFn = __int64 (*)(uintptr_t, const char*, void*);

struct QtQVariantInvokeArg {
    void* metaTypeInterface;
    const char* typeName;
    void* value;
};

FARPROC ResolveQtCoreExport(const char* procName) {
    HMODULE qtCoreModule = GetModuleHandleA("Qt6Core.dll");
    if (!qtCoreModule) {
        qtCoreModule = GetModuleHandleA("Qt5Core.dll");
    }
    return qtCoreModule ? GetProcAddress(qtCoreModule, procName) : nullptr;
}

bool GetFileWriteTime(const std::string& path, FILETIME* writeTime) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) return false;
    *writeTime = data.ftLastWriteTime;
    return true;
}

bool FileTimesDiffer(const FILETIME& left, const FILETIME& right) {
    return CompareFileTime(&left, &right) != 0;
}

std::string GetBlueStacksDataRoot() {
    char value[MAX_PATH] = {};
    DWORD valueSize = sizeof(value);
    HKEY key = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\BlueStacks_nxt", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD type = 0;
        if (RegQueryValueExA(key, "UserDefinedDir", nullptr, &type, reinterpret_cast<LPBYTE>(value), &valueSize) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) &&
            value[0] != '\0') {
            RegCloseKey(key);
            return value;
        }
        RegCloseKey(key);
    }
    return "C:\\ProgramData\\BlueStacks_nxt";
}

std::string GetBrawlStarsLiveCfgPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\InputMapper\\UserFiles\\" + kBrawlStarsPackageName + ".cfg";
}

std::string GetLiveUserFilesFolder() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\InputMapper\\UserFiles";
}

std::string GetWrapperCfgPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\dinput8-config.json";
}

std::string GetDefaultImageMarkerProbeLogPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\dinput8-image-marker-probe.log";
}

std::string GetImageMarkerProbeLogPath() {
    if (!gImageMarkerProbeLogPath.empty()) {
        return gImageMarkerProbeLogPath;
    }
    return GetDefaultImageMarkerProbeLogPath();
}

void AppendImageMarkerProbeLogLine(const char* line) {
    if (!line || line[0] == '\0') return;

    std::string path = GetImageMarkerProbeLogPath();
    HANDLE file = CreateFileA(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }

    DWORD written = 0;
    DWORD length = static_cast<DWORD>(std::strlen(line));
    WriteFile(file, line, length, &written, nullptr);
    CloseHandle(file);
}

void LogImageMarkerProbeCall(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride) {

    if (!gImageMarkerProbeEnabled || mc != gImageMarkerProbeColor || !state) return;

    LONG count = InterlockedIncrement(&gImageMarkerProbeCallLogCount);
    DWORD now = GetTickCount();
    if (count > 50 && now - gImageMarkerProbeLastCallLogTick < 1000) {
        return;
    }
    gImageMarkerProbeLastCallLogTick = now;

    char line[768] = {};
    sprintf_s(
        line,
        "CALL tick=%lu count=%ld caller=%p state=%p mode=%d p4=%d mc=0x%08X cursor=%u maxVerts=%d stride=%d comp=%d type=0x%X flag=0x%02X idxStruct=%p idxData=%p idxType=0x%X colorBuf=%p\n",
        static_cast<unsigned long>(now),
        static_cast<long>(count),
        callerReturnAddress,
        state,
        mode,
        p4,
        mc,
        state->cursor,
        state->maxVerts,
        stride,
        state->compCount,
        state->type,
        state->flag,
        state->idxStruct,
        idxData,
        idxType,
        state->colorBuf);
    AppendImageMarkerProbeLogLine(line);
}

bool IsReadableRange(const void* address, size_t length) {
    if (!address || length == 0) return false;

    uintptr_t current = reinterpret_cast<uintptr_t>(address);
    uintptr_t end = current + length;
    if (end < current) return false;

    while (current < end) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<const void*>(current), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }

        if (mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }

        uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= current) return false;
        current = regionEnd;
    }

    return true;
}

bool SafeCopyMemory(const void* source, void* destination, size_t length) {
    if (!destination || !IsReadableRange(source, length)) return false;

    __try {
        memcpy(destination, source, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool SafeReadValue(const void* source, T* value) {
    return SafeCopyMemory(source, value, sizeof(T));
}

// ========================================================================
// 3b. IMGD TEXTURE SIZE FILTER + MATCH DESCRIPTOR DEBUG
// ========================================================================
// BlueStacks 5.22.286.1003 / 11.4.2026 (HD-Player.exe, imagebase 0x140000000):
//   imgdOnTexImage2D              = VA 0x140401B10 (RVA 0x401B10)
//   imgdOnTexSubImage2D           = VA 0x140401EB0 (RVA 0x401EB0)
//   imgdOnCompressedTexImage2D    = VA 0x140401600 (RVA 0x401600)
//   imgdOnCompressedTexSubImage2D = VA 0x1404017B0 (RVA 0x4017B0)
//   stdUnorderedMapFindOrAdd      = VA 0x1400C30F0 (RVA 0xC30F0)
//
// The imgdOn* functions only maintain the image-detect CRC table; the real GL
// upload happens in BlueStacks' GL layer. Returning early therefore stops tiny
// textures (e.g. "1536 X 1") from entering image detection without affecting
// rendering.
//
// imgdImageDetect inserts each matched descriptor into its matched-image map by
// calling stdUnorderedMapFindOrAdd at 0x1403FEFF8. The descriptor pointer is
// the 3rd argument (r8) and the return address is 0x1403FEFFD. This fires for
// both the TextureCRC path and the DetectColor path, unlike the matcher hook.

constexpr uintptr_t kImgdMatchDescriptorCallSiteRva = 0x3FEFFD;

int EffectiveImgdMinTextureSize() {
    return gImgdMinTextureSize > 4 ? gImgdMinTextureSize : 4;
}

LONG gImgdTinyTextureSkipCount = 0;
DWORD gImgdTinyTextureLastLogTick = 0;

void LogImgdTinyTextureSkip(unsigned int width, unsigned int height, unsigned int minSize) {
    LONG skipCount = InterlockedIncrement(&gImgdTinyTextureSkipCount);
    DWORD now = GetTickCount();
    if (skipCount > 20 && now - gImgdTinyTextureLastLogTick < 2000) {
        return;
    }

    gImgdTinyTextureLastLogTick = now;
    DebugPrint(
        "IMGD tiny texture skipped: %u x %u (min %u, total=%ld)\n",
        width,
        height,
        minSize,
        skipCount);
}

bool ShouldSkipImgdTexture(unsigned int width, unsigned int height) {
    unsigned int minSize = static_cast<unsigned int>(EffectiveImgdMinTextureSize());
    //if (width >= minSize && height >= minSize) {
		if ( (width == 4096 && height == 4096) || (width == 430 && height == 766) ) {
			return false;
		}
        //return false;
    //}

    //LogImgdTinyTextureSkip(width, height, minSize);
    return true;
}

typedef int64_t(__fastcall* ImgdOnTexImage2DFn)(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    unsigned int width,
    unsigned int height,
    int border,
    unsigned int format,
    unsigned int type,
    int64_t pixels);

typedef int64_t(__fastcall* ImgdOnTexSubImage2DFn)(
    uint64_t texture,
    int target,
    int level,
    int64_t xoffset,
    int yoffset,
    unsigned int width,
    unsigned int height,
    unsigned int format,
    unsigned int type,
    int64_t pixels);

typedef void(__fastcall* ImgdOnCompressedTexImage2DFn)(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    int width,
    int height,
    int border,
    int imageSize,
    char* data);

typedef void(__fastcall* ImgdOnCompressedTexSubImage2DFn)(
    uint64_t texture,
    int target,
    int level,
    int64_t xoffset,
    int yoffset,
    int width,
    int height,
    int format,
    int imageSize,
    char* data);

ImgdOnTexImage2DFn pOriginalImgdOnTexImage2D = nullptr;
ImgdOnTexSubImage2DFn pOriginalImgdOnTexSubImage2D = nullptr;
ImgdOnCompressedTexImage2DFn pOriginalImgdOnCompressedTexImage2D = nullptr;
ImgdOnCompressedTexSubImage2DFn pOriginalImgdOnCompressedTexSubImage2D = nullptr;

int64_t __fastcall CustomImgdOnTexImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    unsigned int width,
    unsigned int height,
    int border,
    unsigned int format,
    unsigned int type,
    int64_t pixels) {

    if (ShouldSkipImgdTexture(width, height) || !pOriginalImgdOnTexImage2D) {
        return 0;
    }

    return pOriginalImgdOnTexImage2D(
        texture,
        target,
        level,
        internalformat,
        width,
        height,
        border,
        format,
        type,
        pixels);
}

int64_t __fastcall CustomImgdOnTexSubImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t xoffset,
    int yoffset,
    unsigned int width,
    unsigned int height,
    unsigned int format,
    unsigned int type,
    int64_t pixels) {

    if (ShouldSkipImgdTexture(width, height) || !pOriginalImgdOnTexSubImage2D) {
        return 0;
    }

    return pOriginalImgdOnTexSubImage2D(
        texture,
        target,
        level,
        xoffset,
        yoffset,
        width,
        height,
        format,
        type,
        pixels);
}

void __fastcall CustomImgdOnCompressedTexImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    int width,
    int height,
    int border,
    int imageSize,
    char* data) {

    if (ShouldSkipImgdTexture(
            static_cast<unsigned int>(width > 0 ? width : 0),
            static_cast<unsigned int>(height > 0 ? height : 0)) ||
        !pOriginalImgdOnCompressedTexImage2D) {
        return;
    }

    pOriginalImgdOnCompressedTexImage2D(
        texture,
        target,
        level,
        internalformat,
        width,
        height,
        border,
        imageSize,
        data);
}

void __fastcall CustomImgdOnCompressedTexSubImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t xoffset,
    int yoffset,
    int width,
    int height,
    int format,
    int imageSize,
    char* data) {

    if (ShouldSkipImgdTexture(
            static_cast<unsigned int>(width > 0 ? width : 0),
            static_cast<unsigned int>(height > 0 ? height : 0)) ||
        !pOriginalImgdOnCompressedTexSubImage2D) {
        return;
    }

    pOriginalImgdOnCompressedTexSubImage2D(
        texture,
        target,
        level,
        xoffset,
        yoffset,
        width,
        height,
        format,
        imageSize,
        data);
}

// ========================================================================
// 3c. IMGD MATCH VERTEX COLOR DIAGNOSTICS
// ========================================================================
// The visible color of a tracked image is produced while the game draws it: a
// mostly-white texture sprite is tinted by the draw call's vertex colors, and
// that tint stream is what BlueStacks' color detection searches (hardcoded
// vertex attrib slot 3 in imgdImageDetect). The cfg MatchColor is only the
// stored value, so to learn the color that color detection would actually
// find for a matched image, this section reports the vertex colors around the
// triangle that the image's TextureCoord selected:
//
//   IMGD tri    - the matched triangle's UVs (which atlas sprite the quad is)
//   IMGD slot3  - the triangle's vertex colors plus a histogram of the most
//                 frequent colors in the slot-3 stream of the draw call
//   IMGD alt    - other 4-component unsigned-byte color streams near the
//                 detect context, in case the tint lives in another slot
//
// BlueStacks 5.22.286.1003 / 11.4.2026 (HD-Player.exe, imagebase 0x140000000):
//   imgdDetectFromVertexData = VA 0x1404044C0 (RVA 0x4044C0)
//     call inside imgdImageDetect = VA 0x1403FED9F (return RVA 0x3FEDA4)
//   imgdGetVertexAttribState = VA 0x140403760 (RVA 0x403760)
//
// imgdBuildVertexAttribState stores (detectCtx + 8) in ImgdState.idxStruct, so
// the detect context of the running imgdImageDetect call can be recovered from
// the captured texture-coordinate state as idxStruct - 8. No GL calls are made
// anywhere in this path; everything is read from the engine's own cached
// attribute states.

constexpr uintptr_t kImgdDetectFromVertexDataCallSiteRva = 0x3FEDA4;
constexpr uint32_t kImgdColorScanMaxVertices = 65536;
constexpr size_t kImgdColorHistogramEntries = 48;

typedef char(__fastcall* ImgdDetectFromVertexDataFn)(
    void* state,
    int64_t unused,
    int drawMode,
    float* textureCoord,
    int16_t* outIndices,
    unsigned int count,
    int* outCount,
    int baseVertex);

ImgdDetectFromVertexDataFn pOriginalImgdDetectFromVertexData = nullptr;

ImgdGetVertexAttribStateFn pImgdGetVertexAttribState = nullptr;
bool gImgdColorSlotFallbackEnabled = true;
bool gImgdColorMatchIgnoreAlpha = true;

thread_local int16_t tImgdMatchTriIndices[3] = {};
thread_local void* tImgdMatchUvState = nullptr;
thread_local int tImgdMatchBaseVertex = 0;
thread_local DWORD tImgdMatchTriTick = 0;

bool IsReasonableAttributeState(const ImgdState& attr, uint32_t maxVertex);
bool DecodeAttributeVec2(const ImgdState& attr, uint32_t vertex, double* outU, double* outV);

char __fastcall CustomImgdDetectFromVertexData(
    void* state,
    int64_t unused,
    int drawMode,
    float* textureCoord,
    int16_t* outIndices,
    unsigned int count,
    int* outCount,
    int baseVertex) {

    if (!pOriginalImgdDetectFromVertexData) return 0;

    char result = pOriginalImgdDetectFromVertexData(
        state,
        unused,
        drawMode,
        textureCoord,
        outIndices,
        count,
        outCount,
        baseVertex);

    if (result && outIndices && count >= 3 &&
        gImgdMatchDebugOutputEnabled && gHdPlayerModuleBase) {
        uintptr_t expectedReturnAddress =
            reinterpret_cast<uintptr_t>(gHdPlayerModuleBase) +
            kImgdDetectFromVertexDataCallSiteRva;
        if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == expectedReturnAddress) {
            tImgdMatchTriIndices[0] = outIndices[0];
            tImgdMatchTriIndices[1] = outIndices[1];
            tImgdMatchTriIndices[2] = outIndices[2];
            tImgdMatchUvState = state;
            tImgdMatchBaseVertex = baseVertex;
            tImgdMatchTriTick = GetTickCount();
        }
    }

    return result;
}

// Mirrors imgdInterpolateVertexAttrib's index resolution: the triangle entries
// written by imgdInsideTriangleIndexed are positions in the index stream, not
// vertex ids. colorOnly draws use the position as the vertex id directly.
bool ResolveImgdAttribVertex(
    const ImgdState& attr,
    uint16_t position,
    int baseVertex,
    uint32_t* vertexOut) {

    if (!vertexOut) return false;

    uint32_t vertex = position;
    if (!attr.flag) {
        if (!attr.idxStruct) return false;
        if (attr.idxStruct->data) {
            switch (attr.idxStruct->type) {
            case 0x1401: {
                uint8_t value = 0;
                if (!SafeReadValue(
                        static_cast<const uint8_t*>(attr.idxStruct->data) + position,
                        &value)) {
                    return false;
                }
                vertex = value;
                break;
            }
            case 0x1403: {
                uint16_t value = 0;
                if (!SafeReadValue(
                        static_cast<const uint16_t*>(attr.idxStruct->data) + position,
                        &value)) {
                    return false;
                }
                vertex = value;
                break;
            }
            case 0x1405: {
                uint32_t value = 0;
                if (!SafeReadValue(
                        static_cast<const uint32_t*>(attr.idxStruct->data) + position,
                        &value)) {
                    return false;
                }
                vertex = value;
                break;
            }
            default:
                return false;
            }
            vertex = static_cast<uint32_t>(static_cast<int>(vertex) + baseVertex);
        }
    }

    *vertexOut = vertex;
    return true;
}

uint32_t PackImgdColor(const uint8_t* rgba) {
    return (static_cast<uint32_t>(rgba[0]) << 24) |
           (static_cast<uint32_t>(rgba[1]) << 16) |
           (static_cast<uint32_t>(rgba[2]) << 8) |
           static_cast<uint32_t>(rgba[3]);
}

bool ReadImgdVertexColorBytes(const ImgdState& attr, uint32_t vertex, uint8_t* outRgba) {
    if (!outRgba || !attr.colorBuf || attr.compCount < 3) return false;

    int componentSize = 0;
    switch (attr.type) {
    case 0x1401: componentSize = 1; break; // GL_UNSIGNED_BYTE
    case 0x1406: componentSize = 4; break; // GL_FLOAT
    default: return false;
    }

    int stride = attr.stride > 0 ? attr.stride : attr.compCount * componentSize;
    if (stride < componentSize || stride > 256) return false;

    const uint8_t* element =
        attr.colorBuf + static_cast<size_t>(vertex) * static_cast<size_t>(stride);
    if (!IsReadableRange(element, static_cast<size_t>(stride))) return false;

    int componentCount = attr.compCount > 4 ? 4 : attr.compCount;
    uint8_t rgba[4] = { 0, 0, 0, 0xFF };
    uint8_t raw[64] = {};
    if (!SafeCopyMemory(element, raw, static_cast<size_t>(stride))) return false;

    if (attr.type == 0x1401) {
        for (int i = 0; i < componentCount; ++i) {
            rgba[i] = raw[i];
        }
    } else {
        const float* values = reinterpret_cast<const float*>(raw);
        for (int i = 0; i < componentCount; ++i) {
            if (!std::isfinite(values[i])) return false;
            float clamped = std::max(0.0f, std::min(1.0f, values[i]));
            rgba[i] = static_cast<uint8_t>(clamped * 255.0f + 0.5f);
        }
    }

    memcpy(outRgba, rgba, 4);
    return true;
}

struct ImgdColorCount {
    uint32_t color;
    uint32_t count;
};

// Counts the most frequent packed colors in an attribute color stream. The
// buffer range is validated once; the scan itself is a plain loop guarded by
// SEH so a racing buffer unmap cannot crash the game.
void ScanImgdColorHistogram(
    const ImgdState& attr,
    ImgdColorCount* topColors,
    int topMax,
    uint32_t* distinctOut,
    uint32_t* scannedOut) {

    if (!topColors || topMax <= 0 || !distinctOut || !scannedOut) return;
    *distinctOut = 0;
    *scannedOut = 0;
    for (int i = 0; i < topMax; ++i) {
        topColors[i].color = 0;
        topColors[i].count = 0;
    }

    if (!attr.colorBuf || attr.attribDisabled) return;
    if (attr.type != 0x1401 || attr.compCount < 3) return;

    int stride = attr.stride > 0 ? attr.stride : attr.compCount;
    if (stride < attr.compCount || stride > 256) return;

    uint32_t maxVerts = attr.maxVerts > 0 ? static_cast<uint32_t>(attr.maxVerts) : 0;
    if (maxVerts == 0) return;
    if (maxVerts > kImgdColorScanMaxVertices) maxVerts = kImgdColorScanMaxVertices;

    size_t byteCount = static_cast<size_t>(maxVerts) * static_cast<size_t>(stride);
    if (!IsReadableRange(attr.colorBuf, byteCount)) return;

    ImgdColorCount counts[kImgdColorHistogramEntries] = {};
    size_t distinctCount = 0;
    uint32_t otherCount = 0;

    __try {
        for (uint32_t vertex = 0; vertex < maxVerts; ++vertex) {
            const uint8_t* p =
                attr.colorBuf + static_cast<size_t>(vertex) * static_cast<size_t>(stride);
            uint32_t color = (static_cast<uint32_t>(p[0]) << 24) |
                             (static_cast<uint32_t>(p[1]) << 16) |
                             (static_cast<uint32_t>(p[2]) << 8) |
                             static_cast<uint32_t>(p[3]);

            size_t slot = distinctCount;
            for (size_t i = 0; i < distinctCount; ++i) {
                if (counts[i].color == color) {
                    slot = i;
                    break;
                }
            }
            if (slot < distinctCount) {
                ++counts[slot].count;
            } else if (distinctCount < kImgdColorHistogramEntries) {
                counts[slot].color = color;
                counts[slot].count = 1;
                ++distinctCount;
            } else {
                ++otherCount;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }

    uint32_t distinctTotal = static_cast<uint32_t>(distinctCount) +
                             (otherCount > 0 ? 1u : 0u);
    for (int i = 0; i < topMax; ++i) {
        size_t best = distinctCount;
        for (size_t j = 0; j < distinctCount; ++j) {
            if (counts[j].count == 0) continue;
            if (best == distinctCount || counts[j].count > counts[best].count) {
                best = j;
            }
        }
        if (best == distinctCount) break;
        topColors[i] = counts[best];
        counts[best].count = 0;
    }

    *distinctOut = distinctTotal;
    *scannedOut = maxVerts;
}

// The tint stream can live in a different attrib slot than the hardcoded
// slot 3 depending on how the game batches the draw. Candidates are found by
// scanning the heap neighbourhood of the captured states for ImgdState objects
// that look like 4-component unsigned-byte streams (the same trick the marker
// probe uses to locate UV streams).
void CollectImgdColorStates(
    const void* uvState,
    const void* slot3State,
    const ImgdState** outStates,
    int maxStates,
    int* outCount) {

    if (!outStates || !outCount) return;
    *outCount = 0;
    if (!uvState || maxStates <= 0) return;

    const uintptr_t anchors[2] = {
        reinterpret_cast<uintptr_t>(uvState),
        reinterpret_cast<uintptr_t>(slot3State),
    };

    for (int anchorIndex = 0; anchorIndex < 2; ++anchorIndex) {
        const uintptr_t anchor = anchors[anchorIndex];
        if (anchor == 0) continue;

        for (int offset = -0x1400; offset <= 0x1400; offset += 0x10) {
            if (*outCount >= maxStates) return;

            const void* address =
                reinterpret_cast<const void*>(static_cast<uintptr_t>(
                    static_cast<intptr_t>(anchor) + offset));
            if (address == uvState || address == slot3State) continue;

            ImgdState candidate = {};
            if (!SafeReadValue(address, &candidate)) continue;
            if (!IsReasonableAttributeState(candidate, 0)) continue;
            if (candidate.attribDisabled || candidate.compCount != 4) continue;
            if (candidate.type != 0x1401 || !candidate.colorBuf) continue;
            if (candidate.maxVerts <= 0 || candidate.maxVerts > 1000000) continue;
            if (candidate.stride <= 0 || candidate.stride > 256) continue;
            if (!IsReadableRange(candidate.colorBuf, 4)) continue;

            bool duplicate = false;
            for (int i = 0; i < *outCount; ++i) {
                if (outStates[i] == &candidate) { duplicate = true; break; }
                ImgdState known = {};
                if (!SafeReadValue(outStates[i], &known)) continue;
                if (known.colorBuf == candidate.colorBuf &&
                    known.stride == candidate.stride) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;

            outStates[(*outCount)++] = static_cast<const ImgdState*>(address);
        }
    }
}

void LogImgdMatchVertexColors() {
    if (!tImgdMatchUvState) return;
    if (GetTickCount() - tImgdMatchTriTick > 500) return;

    ImgdState uvState = {};
    if (!SafeReadValue(tImgdMatchUvState, &uvState)) return;
    if (!uvState.idxStruct) return;

    uintptr_t detectCtx = reinterpret_cast<uintptr_t>(uvState.idxStruct) - 8;
    if (!IsReadableRange(reinterpret_cast<const void*>(detectCtx), 0x58)) return;

    DebugPrint(
        "IMGD uvstate stride=%d comp=%d type=0x%X maxVerts=%d buf=%p\n",
        uvState.stride,
        uvState.compCount,
        uvState.type,
        uvState.maxVerts,
        static_cast<const void*>(uvState.colorBuf));

    // Raw bytes around each matched vertex of the UV stream. When the game
    // uses an interleaved vertex layout (position/uv/tint), the tint bytes sit
    // next to the UV pair and can be decoded from this dump.
    if (uvState.colorBuf && uvState.stride > 0 && uvState.stride <= 32 &&
        uvState.maxVerts > 0) {
        for (int i = 0; i < 3; ++i) {
            uint32_t vertex = 0;
            if (!ResolveImgdAttribVertex(
                    uvState,
                    static_cast<uint16_t>(tImgdMatchTriIndices[i]),
                    tImgdMatchBaseVertex,
                    &vertex)) {
                break;
            }

            size_t stride = static_cast<size_t>(uvState.stride);
            const uint8_t* begin = uvState.colorBuf +
                                   static_cast<size_t>(vertex) * stride -
                                   (stride - static_cast<size_t>(uvState.compCount) * 2u);
            size_t length = stride + static_cast<size_t>(uvState.compCount) * 2u;
            if (length > 64) length = 64;
            if (!IsReadableRange(begin, length)) continue;

            uint8_t bytes[64] = {};
            if (!SafeCopyMemory(begin, bytes, length)) continue;

            char hex[64 * 3 + 1] = {};
            size_t used = 0;
            for (size_t b = 0; b < length; ++b) {
                used += static_cast<size_t>(
                    sprintf_s(hex + used, sizeof(hex) - used, "%02X ", bytes[b]));
                if (used >= sizeof(hex) - 4) break;
            }
            DebugPrint("IMGD uvtri v%u=%s\n", vertex, hex);
        }
    }

    double triUv[3][2] = {};
    bool haveUvs = true;
    for (int i = 0; i < 3; ++i) {
        uint32_t vertex = 0;
        if (!ResolveImgdAttribVertex(
                uvState,
                static_cast<uint16_t>(tImgdMatchTriIndices[i]),
                tImgdMatchBaseVertex,
                &vertex) ||
            !DecodeAttributeVec2(uvState, vertex, &triUv[i][0], &triUv[i][1])) {
            haveUvs = false;
            break;
        }
    }

    if (haveUvs) {
        double centroidU = (triUv[0][0] + triUv[1][0] + triUv[2][0]) / 3.0;
        double centroidV = (triUv[0][1] + triUv[1][1] + triUv[2][1]) / 3.0;
        DebugPrint(
            "IMGD tri uv=((%.4f,%.4f),(%.4f,%.4f),(%.4f,%.4f)) centroid=(%.4f,%.4f)\n",
            triUv[0][0],
            triUv[0][1],
            triUv[1][0],
            triUv[1][1],
            triUv[2][0],
            triUv[2][1],
            centroidU,
            centroidV);
    } else {
        DebugPrint("IMGD tri uv=unavailable\n");
    }

    if (!pImgdGetVertexAttribState) return;

    void* slot3State = pImgdGetVertexAttribState(reinterpret_cast<void*>(detectCtx), 3);
    if (slot3State) {
        ImgdState colorState = {};
        if (SafeReadValue(slot3State, &colorState) && !colorState.attribDisabled &&
            colorState.colorBuf) {
            uint8_t triColors[3][4] = {};
            uint32_t vertexIds[3] = {};
            bool haveTriColors = true;
            for (int i = 0; i < 3; ++i) {
                if (!ResolveImgdAttribVertex(
                        colorState,
                        static_cast<uint16_t>(tImgdMatchTriIndices[i]),
                        tImgdMatchBaseVertex,
                        &vertexIds[i]) ||
                    !ReadImgdVertexColorBytes(colorState, vertexIds[i], triColors[i])) {
                    haveTriColors = false;
                    break;
                }
            }

            if (haveTriColors) {
                DebugPrint(
                    "IMGD slot3 tri vids=(%u,%u,%u) colors=(0x%08X,0x%08X,0x%08X)\n",
                    vertexIds[0],
                    vertexIds[1],
                    vertexIds[2],
                    PackImgdColor(triColors[0]),
                    PackImgdColor(triColors[1]),
                    PackImgdColor(triColors[2]));
            } else {
                DebugPrint("IMGD slot3 tri colors=unavailable\n");
            }

            ImgdColorCount topColors[6] = {};
            uint32_t distinct = 0;
            uint32_t scanned = 0;
            ScanImgdColorHistogram(colorState, topColors, 6, &distinct, &scanned);
            if (scanned > 0) {
                DebugPrint(
                    "IMGD slot3 maxVerts=%d scanned=%u distinct=%u top:",
                    colorState.maxVerts,
                    scanned,
                    distinct);
                for (int i = 0; i < 6 && topColors[i].count > 0; ++i) {
                    DebugPrint(" 0x%08X x%u", topColors[i].color, topColors[i].count);
                }
                DebugPrint("\n");
            }
        } else {
            DebugPrint("IMGD slot3 unavailable (disabled or no buffer)\n");
        }
    } else {
        DebugPrint("IMGD slot3 state=null\n");
    }

    const ImgdState* altStates[3] = {};
    int altCount = 0;
    CollectImgdColorStates(tImgdMatchUvState, slot3State, altStates, 3, &altCount);
    for (int i = 0; i < altCount; ++i) {
        ImgdState altState = {};
        if (!SafeReadValue(altStates[i], &altState)) continue;

        ImgdColorCount topColors[4] = {};
        uint32_t distinct = 0;
        uint32_t scanned = 0;
        ScanImgdColorHistogram(altState, topColors, 4, &distinct, &scanned);
        if (scanned == 0) continue;

        DebugPrint(
            "IMGD alt state@%p stride=%d comp=%d type=0x%X maxVerts=%d scanned=%u distinct=%u top:",
            altStates[i],
            altState.stride,
            altState.compCount,
            altState.type,
            altState.maxVerts,
            scanned,
            distinct);
        for (int j = 0; j < 4 && topColors[j].count > 0; ++j) {
            DebugPrint(" 0x%08X x%u", topColors[j].color, topColors[j].count);
        }
        DebugPrint("\n");
    }

    // Enumerate every attribute slot of this draw call: the tint stream may
    // live in a slot other than the hardcoded marker slot 3. Building a state
    // uses the engine's own cached-attribute path, exactly like the engine's
    // later imgdGetVertexAttribState(detectCtx, vertexIndex) query.
    if (!pImgdGetVertexAttribState) return;
    for (int slot = 0; slot < 16; ++slot) {
        if (slot == 3) continue;
        void* statePtr = pImgdGetVertexAttribState(reinterpret_cast<void*>(detectCtx), slot);
        if (!statePtr || statePtr == slot3State) continue;

        ImgdState slotState = {};
        if (!SafeReadValue(statePtr, &slotState)) continue;
        if (slotState.attribDisabled || !slotState.colorBuf) continue;
        if (slotState.type != 0x1401 || slotState.compCount < 3) continue;

        ImgdColorCount topColors[4] = {};
        uint32_t distinct = 0;
        uint32_t scanned = 0;
        ScanImgdColorHistogram(slotState, topColors, 4, &distinct, &scanned);
        if (scanned == 0) continue;

        DebugPrint(
            "IMGD slot%d stride=%d maxVerts=%d scanned=%u distinct=%u top:",
            slot,
            slotState.stride,
            slotState.maxVerts,
            scanned,
            distinct);
        for (int j = 0; j < 4 && topColors[j].count > 0; ++j) {
            DebugPrint(" 0x%08X x%u", topColors[j].color, topColors[j].count);
        }
        DebugPrint("\n");
    }
}

// ImageDetectDescriptor layout: imageId std::string at +0x00, DetectColor at
// +0x40, MatchColor at +0x44, TextureCRC at +0x48.
struct ImgdDescriptorMatchInfo {
    char imageId[160];
    uint8_t detectColor;
    uint32_t matchColor;
    uint32_t textureCrc;
};

bool ReadImgdDescriptorMatchInfo(const void* descriptor, ImgdDescriptorMatchInfo* info) {
    if (!descriptor || !info) return false;
    memset(info, 0, sizeof(*info));

    const uint8_t* base = static_cast<const uint8_t*>(descriptor);
    size_t idLength = 0;
    size_t idCapacity = 0;
    if (!SafeReadValue(base + 0x10, &idLength)) return false;
    if (!SafeReadValue(base + 0x18, &idCapacity)) return false;

    if (idLength > 0) {
        if (idLength + 1 > sizeof(info->imageId) || idLength > 4096) {
            strcpy_s(info->imageId, "<too long>");
        } else {
            const char* idData = nullptr;
            if (idCapacity >= 0x10) {
                if (!SafeReadValue(base + 0x00, &idData) || !idData) return false;
            } else {
                idData = reinterpret_cast<const char*>(base);
            }

            if (!SafeCopyMemory(idData, info->imageId, idLength)) return false;
            info->imageId[idLength] = '\0';
        }
    }

    if (!SafeReadValue(base + 0x40, &info->detectColor)) return false;
    if (!SafeReadValue(base + 0x44, &info->matchColor)) return false;
    if (!SafeReadValue(base + 0x48, &info->textureCrc)) return false;
    return true;
}

typedef int64_t(__fastcall* StdUnorderedMapFindOrAddFn)(
    void* map,
    int64_t scratch,
    void* descriptor);

StdUnorderedMapFindOrAddFn pOriginalStdUnorderedMapFindOrAdd = nullptr;

int64_t __fastcall CustomStdUnorderedMapFindOrAdd(void* map, int64_t scratch, void* descriptor) {
    void* returnAddress = _ReturnAddress();

    if (gImgdMatchDebugOutputEnabled && gHdPlayerModuleBase && descriptor) {
        uintptr_t expectedReturnAddress =
            reinterpret_cast<uintptr_t>(gHdPlayerModuleBase) + kImgdMatchDescriptorCallSiteRva;
        if (reinterpret_cast<uintptr_t>(returnAddress) == expectedReturnAddress) {
            __try {
                ImgdDescriptorMatchInfo info = {};
                if (ReadImgdDescriptorMatchInfo(descriptor, &info)) {
                    if (info.detectColor) {
                        // DetectColor images only match when this exact vertex
                        // color is present, so the cfg value is the found color.
                        DebugPrint(
                            "IMGD match imageId=%s crc=0x%08X color=0x%08X detectColor=1\n",
                            info.imageId[0] ? info.imageId : "<empty>",
                            info.textureCrc,
                            info.matchColor);
                    } else {
                        DebugPrint(
                            "IMGD match imageId=%s crc=0x%08X detectColor=0\n",
                            info.imageId[0] ? info.imageId : "<empty>",
                            info.textureCrc);
                        LogImgdMatchVertexColors();
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }

    if (!pOriginalStdUnorderedMapFindOrAdd) {
        return 0;
    }

    return pOriginalStdUnorderedMapFindOrAdd(map, scratch, descriptor);
}

bool IsSupportedAttributeType(int type) {
    return type == 0x1406 || // GL_FLOAT
           type == 0x1401 || // GL_UNSIGNED_BYTE
           type == 0x1402 || // GL_SHORT
           type == 0x1403 || // GL_UNSIGNED_SHORT
           type == 0x1404 || // GL_INT
           type == 0x1405;   // GL_UNSIGNED_INT
}

bool IsReasonableAttributeState(const ImgdState& attr, uint32_t maxVertex) {
    if (!attr.colorBuf) return false;
    if (attr.maxVerts <= 0 || static_cast<uint32_t>(attr.maxVerts) <= maxVertex) return false;
    if (attr.maxVerts > 1000000) return false;
    if (attr.stride <= 0 || attr.stride > 256) return false;
    if (attr.compCount < 2 || attr.compCount > 4) return false;
    if (!IsSupportedAttributeType(attr.type)) return false;
    return true;
}

bool DecodeAttributeVec2(const ImgdState& attr, uint32_t vertex, double* outU, double* outV) {
    if (!outU || !outV || !IsReasonableAttributeState(attr, vertex)) return false;

    const uint8_t* element = attr.colorBuf + (static_cast<size_t>(vertex) * static_cast<size_t>(attr.stride));
    if (!IsReadableRange(element, static_cast<size_t>(attr.stride))) return false;

    if (attr.type == 0x1406) {
        float values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        if (!std::isfinite(values[0]) || !std::isfinite(values[1])) return false;
        *outU = values[0];
        *outV = values[1];
        return true;
    }

    if (attr.type == 0x1403) {
        uint16_t values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        *outU = static_cast<double>(values[0]) / 65535.0;
        *outV = static_cast<double>(values[1]) / 65535.0;
        return true;
    }

    if (attr.type == 0x1402) {
        int16_t values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        *outU = std::max(-1.0, static_cast<double>(values[0]) / 32767.0);
        *outV = std::max(-1.0, static_cast<double>(values[1]) / 32767.0);
        return true;
    }

    if (attr.type == 0x1401) {
        uint8_t values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        *outU = static_cast<double>(values[0]) / 255.0;
        *outV = static_cast<double>(values[1]) / 255.0;
        return true;
    }

    if (attr.type == 0x1405) {
        uint32_t values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        *outU = static_cast<double>(values[0]) / 4294967295.0;
        *outV = static_cast<double>(values[1]) / 4294967295.0;
        return true;
    }

    if (attr.type == 0x1404) {
        int32_t values[2] = {};
        if (!SafeCopyMemory(element, values, sizeof(values))) return false;
        *outU = std::max(-1.0, static_cast<double>(values[0]) / 2147483647.0);
        *outV = std::max(-1.0, static_cast<double>(values[1]) / 2147483647.0);
        return true;
    }

    return false;
}

bool LooksLikeUvTriangle(double u0, double v0, double u1, double v1, double u2, double v2) {
    double values[] = { u0, v0, u1, v1, u2, v2 };
    for (double value : values) {
        if (!std::isfinite(value) || value < -0.001 || value > 1.001) {
            return false;
        }
    }

    double spanU = std::max({ u0, u1, u2 }) - std::min({ u0, u1, u2 });
    double spanV = std::max({ v0, v1, v2 }) - std::min({ v0, v1, v2 });
    if (spanU < 0.000001 && spanV < 0.000001) return false;
    return spanU <= 0.25 && spanV <= 0.25;
}

struct UvProbeCandidate {
    int offset;
    ImgdState attr;
    double u0;
    double v0;
    double u1;
    double v1;
    double u2;
    double v2;
    double score;
};

bool TryFindRuntimeUv(
    ImgdState* colorState,
    uint32_t v0,
    uint32_t v1,
    uint32_t v2,
    char* bestText,
    size_t bestTextSize,
    char* candidatesText,
    size_t candidatesTextSize) {

    if (bestText && bestTextSize > 0) bestText[0] = '\0';
    if (candidatesText && candidatesTextSize > 0) candidatesText[0] = '\0';
    if (!colorState) return false;

    uint32_t maxVertex = std::max({ v0, v1, v2 });
    uintptr_t stateAddress = reinterpret_cast<uintptr_t>(colorState);
    std::vector<UvProbeCandidate> candidates;

    for (int offset = -0x1400; offset <= 0x1400; offset += 0x10) {
        ImgdState attr = {};
        const void* attrAddress = reinterpret_cast<const void*>(stateAddress + offset);
        if (!SafeReadValue(attrAddress, &attr)) {
            continue;
        }

        if (!IsReasonableAttributeState(attr, maxVertex)) {
            continue;
        }

        if (offset == 0 || attr.colorBuf == colorState->colorBuf) {
            continue;
        }

        double u0 = 0.0, vv0 = 0.0, u1 = 0.0, vv1 = 0.0, u2 = 0.0, vv2 = 0.0;
        if (!DecodeAttributeVec2(attr, v0, &u0, &vv0) ||
            !DecodeAttributeVec2(attr, v1, &u1, &vv1) ||
            !DecodeAttributeVec2(attr, v2, &u2, &vv2)) {
            continue;
        }

        if (!LooksLikeUvTriangle(u0, vv0, u1, vv1, u2, vv2)) {
            continue;
        }

        double spanU = std::max({ u0, u1, u2 }) - std::min({ u0, u1, u2 });
        double spanV = std::max({ vv0, vv1, vv2 }) - std::min({ vv0, vv1, vv2 });
        double score = (attr.type == 0x1406 ? 0.0 : 8.0) +
                       (attr.compCount == 2 ? 0.0 : 1.0) +
                       ((spanU + spanV) * 20.0) +
                       (std::abs(offset) * 0.0001);
        candidates.push_back({ offset, attr, u0, vv0, u1, vv1, u2, vv2, score });
    }

    if (candidates.empty()) {
        return false;
    }

    std::sort(candidates.begin(), candidates.end(), [](const UvProbeCandidate& a, const UvProbeCandidate& b) {
        return a.score < b.score;
    });

    const UvProbeCandidate& best = candidates.front();
    if (bestText && bestTextSize > 0) {
        sprintf_s(
            bestText,
            bestTextSize,
            " bestUv=(%.10f,%.10f) uvSource=state%+d stride=%d comp=%d type=0x%X uvTri=((%.10f,%.10f),(%.10f,%.10f),(%.10f,%.10f))",
            best.u0,
            best.v0,
            best.offset,
            best.attr.stride,
            best.attr.compCount,
            best.attr.type,
            best.u0,
            best.v0,
            best.u1,
            best.v1,
            best.u2,
            best.v2);
    }

    if (candidatesText && candidatesTextSize > 0) {
        candidatesText[0] = '\0';
        size_t limit = std::min<size_t>(candidates.size(), 6);
        for (size_t i = 0; i < limit; ++i) {
            const UvProbeCandidate& item = candidates[i];
            char part[384] = {};
            sprintf_s(
                part,
                " uvCandidate%zu=state%+d/type=0x%X/comp=%d/stride=%d/uv0=(%.6f,%.6f)/uv1=(%.6f,%.6f)/uv2=(%.6f,%.6f)/score=%.3f",
                i + 1,
                item.offset,
                item.attr.type,
                item.attr.compCount,
                item.attr.stride,
                item.u0,
                item.v0,
                item.u1,
                item.v1,
                item.u2,
                item.v2,
                item.score);
            strcat_s(candidatesText, candidatesTextSize, part);
        }
    }

    return true;
}

template<typename T>
int FindFirstIndexPosition(const T* data, uint32_t maxEntries, uint32_t vertex) {
    if (!data) return -1;
    for (uint32_t i = 0; i < maxEntries; ++i) {
        if (static_cast<uint32_t>(data[i]) == vertex) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void LogImageMarkerProbeScan(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride) {

    if (!gImageMarkerProbeEnabled || mc != gImageMarkerProbeColor || !state || !state->colorBuf) return;

    // CALL logging is already throttled. Reuse that count so the deeper scan
    // happens only on the first few probe hits plus occasional later samples.
    LONG callCount = gImageMarkerProbeCallLogCount;
    if (callCount > 60 && (callCount % 50) != 0) {
        return;
    }

    uint8_t t0 = (mc >> 24) & 0xFF;
    uint8_t t1 = (mc >> 16) & 0xFF;
    uint8_t t2 = (mc >> 8) & 0xFF;
    uint8_t t3 = mc & 0xFF;

    uint32_t maxVerts = state->maxVerts > 0 ? static_cast<uint32_t>(state->maxVerts) : 0;
    uint32_t exactCount = 0;
    char details[512] = {};
    size_t used = 0;

    for (uint32_t vertex = 0; vertex < maxVerts; ++vertex) {
        const uint8_t* cPtr = state->colorBuf + (vertex * stride);
        if (cPtr[0] != t0 || cPtr[1] != t1 || cPtr[2] != t2 || cPtr[3] != t3) {
            continue;
        }

        int pos8 = -1;
        int pos16 = -1;
        int pos32 = -1;
        if (idxData) {
            pos8 = FindFirstIndexPosition(reinterpret_cast<const uint8_t*>(idxData), maxVerts, vertex);
            pos16 = FindFirstIndexPosition(reinterpret_cast<const uint16_t*>(idxData), maxVerts, vertex);
            pos32 = FindFirstIndexPosition(reinterpret_cast<const uint32_t*>(idxData), maxVerts, vertex);
        }

        if (exactCount < 8) {
            int written = sprintf_s(
                details + used,
                sizeof(details) - used,
                " v%u(idx8=%d idx16=%d idx32=%d)",
                vertex,
                pos8,
                pos16,
                pos32);
            if (written > 0) {
                used += static_cast<size_t>(written);
                if (used >= sizeof(details)) {
                    used = sizeof(details) - 1;
                }
            }
        }
        ++exactCount;
    }

    char line[1024] = {};
    sprintf_s(
        line,
        "SCAN tick=%lu caller=%p state=%p mode=%d p4=%d mc=0x%08X exactVertices=%u cursor=%u maxVerts=%u stride=%d idxType=0x%X idxData=%p%s\n",
        static_cast<unsigned long>(GetTickCount()),
        callerReturnAddress,
        state,
        mode,
        p4,
        mc,
        exactCount,
        state->cursor,
        maxVerts,
        stride,
        idxType,
        idxData,
        details);
    AppendImageMarkerProbeLogLine(line);
}

void LogImageMarkerProbeMatch(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride,
    uint32_t streamIndex,
    uint32_t v0,
    uint32_t v1,
    uint32_t v2,
    const uint8_t* colorPtr) {

    if (!gImageMarkerProbeEnabled || mc != gImageMarkerProbeColor || !state || !colorPtr) return;

    LONG count = InterlockedIncrement(&gImageMarkerProbeMatchLogCount);
    if (count > 500) {
        return;
    }

    DWORD now = GetTickCount();
    char uvBest[512] = {};
    char uvCandidates[2304] = {};
    TryFindRuntimeUv(state, v0, v1, v2, uvBest, sizeof(uvBest), uvCandidates, sizeof(uvCandidates));

    char line[4096] = {};
    sprintf_s(
        line,
        "MATCH tick=%lu count=%ld caller=%p state=%p mode=%d p4=%d mc=0x%08X stream=(%u,%u,%u) vertices=(%u,%u,%u) color=(%02X,%02X,%02X,%02X) cursorBefore=%u maxVerts=%d stride=%d comp=%d type=0x%X flag=0x%02X idxStruct=%p idxData=%p idxType=0x%X colorBuf=%p%s%s\n",
        static_cast<unsigned long>(now),
        static_cast<long>(count),
        callerReturnAddress,
        state,
        mode,
        p4,
        mc,
        streamIndex,
        streamIndex + 1,
        streamIndex + 2,
        v0,
        v1,
        v2,
        colorPtr[0],
        colorPtr[1],
        colorPtr[2],
        colorPtr[3],
        state->cursor,
        state->maxVerts,
        stride,
        state->compCount,
        state->type,
        state->flag,
        state->idxStruct,
        idxData,
        idxType,
        state->colorBuf,
        uvBest,
        uvCandidates);
    AppendImageMarkerProbeLogLine(line);
}

std::string GetBrawlStarsReloadRequestPath() {
    return GetBrawlStarsLiveCfgPath() + ".reload";
}

struct ReloadMarkerState {
    std::string reloadPath;
    std::string cfgPath;
    std::string packageName;
    FILETIME writeTime = {};
};

struct DesiredCfgState {
    std::string cfgPath;
    std::string packageName;
    std::string contents;
    ULONGLONG restoreUntilMs = 0;
};

CRITICAL_SECTION gDesiredCfgLock = {};
bool gDesiredCfgLockInitialized = false;
std::vector<DesiredCfgState> gDesiredCfgStates;

// BlueStacks re-writes the package cfg from its in-memory copy right after a reload
// (and while the scheme is being applied). The wrapper restores the editor-saved file
// when that happens, but only for a short window. Restoring for the whole session
// would keep overwriting configs the user later edited in the native BlueStacks
// controls editor, which made those edits invisible to the cfg editor.
constexpr ULONGLONG kEditorSavedCfgRestoreWindowMs = 15000;

std::string GetPackageNameFromCfgPath(const std::string& cfgPath) {
    size_t slashPos = cfgPath.find_last_of("\\/");
    size_t nameStart = slashPos == std::string::npos ? 0 : slashPos + 1;
    size_t cfgExtPos = cfgPath.rfind(".cfg");
    if (cfgExtPos == std::string::npos || cfgExtPos < nameStart) {
        return {};
    }

    return cfgPath.substr(nameStart, cfgExtPos - nameStart);
}

std::vector<ReloadMarkerState> DiscoverReloadMarkers() {
    std::vector<ReloadMarkerState> markers;
    std::string userFilesFolder = GetLiveUserFilesFolder();
    std::string searchPath = userFilesFolder + "\\*.cfg.reload";

    WIN32_FIND_DATAA findData = {};
    HANDLE findHandle = FindFirstFileA(searchPath.c_str(), &findData);
    if (findHandle == INVALID_HANDLE_VALUE) {
        return markers;
    }

    do {
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }

        std::string reloadPath = userFilesFolder + "\\" + findData.cFileName;
        std::string cfgPath = reloadPath;
        constexpr const char* reloadSuffix = ".reload";
        if (cfgPath.size() <= std::strlen(reloadSuffix)) {
            continue;
        }

        cfgPath.resize(cfgPath.size() - std::strlen(reloadSuffix));
        std::string packageName = GetPackageNameFromCfgPath(cfgPath);
        if (packageName.empty()) {
            continue;
        }

        ReloadMarkerState marker = {};
        marker.reloadPath = std::move(reloadPath);
        marker.cfgPath = std::move(cfgPath);
        marker.packageName = std::move(packageName);
        marker.writeTime = findData.ftLastWriteTime;
        markers.push_back(std::move(marker));
    } while (FindNextFileA(findHandle, &findData));

    FindClose(findHandle);
    return markers;
}

const ReloadMarkerState* FindReloadMarkerState(
    const std::vector<ReloadMarkerState>& markers,
    const std::string& reloadPath) {

    for (const ReloadMarkerState& marker : markers) {
        if (marker.reloadPath == reloadPath) {
            return &marker;
        }
    }

    return nullptr;
}

bool ReadWholeFile(const std::string& path, std::string* contents) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    contents->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !contents->empty();
}

bool WriteWholeFileAtomically(const std::string& path, const std::string& contents) {
    size_t slashPos = path.find_last_of("\\/");
    std::string folder = slashPos == std::string::npos ? "." : path.substr(0, slashPos);
    std::string fileName = slashPos == std::string::npos ? path : path.substr(slashPos + 1);

    std::string tempPath = folder + "\\" + fileName +
        ".restore." +
        std::to_string(GetCurrentProcessId()) +
        "." +
        std::to_string(GetCurrentThreadId()) +
        "." +
        std::to_string(GetTickCount()) +
        ".tmp";

    HANDLE file = CreateFileA(
        tempPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DebugPrint("KMM live reload: failed to create temp restore file %s error=%lu\n", tempPath.c_str(), GetLastError());
        return false;
    }

    bool ok = true;
    const char* data = contents.data();
    size_t remaining = contents.size();
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written != chunk) {
            DebugPrint("KMM live reload: failed to write temp restore file %s error=%lu\n", tempPath.c_str(), GetLastError());
            ok = false;
            break;
        }

        data += written;
        remaining -= written;
    }

    if (ok) {
        FlushFileBuffers(file);
    }

    CloseHandle(file);

    if (!ok) {
        DeleteFileA(tempPath.c_str());
        return false;
    }

    if (!MoveFileExA(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
        DebugPrint("KMM live reload: failed to replace cfg %s from %s error=%lu\n", path.c_str(), tempPath.c_str(), GetLastError());
        DeleteFileA(tempPath.c_str());
        return false;
    }

    return true;
}

void RememberEditorSavedCfg(const std::string& cfgPath, const std::string& packageName) {
    if (!gDesiredCfgLockInitialized) return;

    std::string contents;
    if (!ReadWholeFile(cfgPath, &contents)) {
        DebugPrint("KMM live reload: could not cache editor-saved cfg %s\n", cfgPath.c_str());
        return;
    }

    EnterCriticalSection(&gDesiredCfgLock);
    auto existing = std::find_if(
        gDesiredCfgStates.begin(),
        gDesiredCfgStates.end(),
        [&](const DesiredCfgState& state) {
            return state.cfgPath == cfgPath;
        });

    ULONGLONG restoreUntilMs = GetTickCount64() + kEditorSavedCfgRestoreWindowMs;
    if (existing == gDesiredCfgStates.end()) {
        gDesiredCfgStates.push_back(DesiredCfgState{ cfgPath, packageName, std::move(contents), restoreUntilMs });
    } else {
        existing->packageName = packageName;
        existing->contents = std::move(contents);
        existing->restoreUntilMs = restoreUntilMs;
    }

    LeaveCriticalSection(&gDesiredCfgLock);
    DebugPrint("KMM live reload: cached editor-saved cfg package=%s path=%s\n", packageName.c_str(), cfgPath.c_str());
}

void RestoreEditorSavedCfgsSnapshot(const std::vector<DesiredCfgState>& snapshot) {
    for (const DesiredCfgState& state : snapshot) {
        std::string currentContents;
        bool currentRead = ReadWholeFile(state.cfgPath, &currentContents);
        if (currentRead && currentContents == state.contents) {
            continue;
        }

        if (WriteWholeFileAtomically(state.cfgPath, state.contents)) {
            DebugPrint(
                "KMM live reload: restored editor-saved cfg package=%s path=%s\n",
                state.packageName.c_str(),
                state.cfgPath.c_str());
        }
    }
}

void RestoreEditorSavedCfgs() {
    if (!gDesiredCfgLockInitialized) return;

    std::vector<DesiredCfgState> snapshot;
    std::vector<std::string> expiredPaths;
    ULONGLONG now = GetTickCount64();

    EnterCriticalSection(&gDesiredCfgLock);
    for (auto it = gDesiredCfgStates.begin(); it != gDesiredCfgStates.end();) {
        if (now < it->restoreUntilMs) {
            snapshot.push_back(*it);
            ++it;
            continue;
        }

        expiredPaths.push_back(it->cfgPath);
        it = gDesiredCfgStates.erase(it);
    }
    LeaveCriticalSection(&gDesiredCfgLock);

    for (const std::string& expiredPath : expiredPaths) {
        DebugPrint("KMM live reload: dropped editor-saved cfg snapshot after restore window %s\n", expiredPath.c_str());
    }

    RestoreEditorSavedCfgsSnapshot(snapshot);
}

void RestoreEditorSavedCfgsOnProcessDetach() {
    // Detach uses the same expiring snapshots so an old editor snapshot cannot
    // overwrite config changes made later in the native BlueStacks controls editor.
    RestoreEditorSavedCfgs();
}

uintptr_t ModuleAddressFromRva(HMODULE hMod, uintptr_t rva) {
    if (!IsRvaInsideModule(hMod, rva)) return 0;
    return reinterpret_cast<uintptr_t>(hMod) + rva;
}

bool IsJsonWhitespace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t SkipJsonWhitespace(const std::string& json, size_t pos, size_t end) {
    while (pos < end && IsJsonWhitespace(json[pos])) {
        ++pos;
    }
    return pos;
}

int HexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool ParseJsonStringAt(const std::string& json, size_t quotePos, size_t end, std::string* value, size_t* nextPos) {
    if (quotePos >= end || json[quotePos] != '"') return false;

    std::string parsed;
    for (size_t pos = quotePos + 1; pos < end; ++pos) {
        char c = json[pos];
        if (c == '"') {
            *value = std::move(parsed);
            *nextPos = pos + 1;
            return true;
        }

        if (c != '\\') {
            parsed.push_back(c);
            continue;
        }

        if (++pos >= end) return false;
        char escaped = json[pos];
        switch (escaped) {
        case '"': parsed.push_back('"'); break;
        case '\\': parsed.push_back('\\'); break;
        case '/': parsed.push_back('/'); break;
        case 'b': parsed.push_back('\b'); break;
        case 'f': parsed.push_back('\f'); break;
        case 'n': parsed.push_back('\n'); break;
        case 'r': parsed.push_back('\r'); break;
        case 't': parsed.push_back('\t'); break;
        case 'u':
            if (pos + 4 >= end) return false;
            {
                int value16 = 0;
                for (int i = 0; i < 4; ++i) {
                    int digit = HexDigitValue(json[pos + 1 + i]);
                    if (digit < 0) return false;
                    value16 = (value16 << 4) | digit;
                }
                pos += 4;
                parsed.push_back(value16 >= 0 && value16 <= 0x7F ? static_cast<char>(value16) : '?');
            }
            break;
        default:
            parsed.push_back(escaped);
            break;
        }
    }

    return false;
}

size_t FindMatchingJsonToken(const std::string& json, size_t openPos, size_t end, char openToken, char closeToken) {
    if (openPos >= end || json[openPos] != openToken) return std::string::npos;

    std::vector<char> expectedClosers;
    expectedClosers.push_back(closeToken);
    for (size_t pos = openPos; pos < end; ++pos) {
        char c = json[pos];
        if (c == '"') {
            std::string ignored;
            size_t afterString = pos;
            if (!ParseJsonStringAt(json, pos, end, &ignored, &afterString)) {
                return std::string::npos;
            }
            pos = afterString - 1;
            continue;
        }

        if (pos != openPos && (c == '{' || c == '[')) {
            expectedClosers.push_back(c == '{' ? '}' : ']');
        } else if (c == '}' || c == ']') {
            if (expectedClosers.empty() || expectedClosers.back() != c) {
                return std::string::npos;
            }

            expectedClosers.pop_back();
            if (expectedClosers.empty()) {
                return pos;
            }
        }
    }

    return std::string::npos;
}

bool FindTopLevelJsonKeyValueStart(
    const std::string& json,
    size_t objectStart,
    size_t objectEnd,
    const char* key,
    size_t* valueStart) {

    if (objectStart >= objectEnd || json[objectStart] != '{') return false;

    int depth = 1;
    for (size_t pos = objectStart + 1; pos < objectEnd; ++pos) {
        char c = json[pos];
        if (c == '"') {
            std::string parsedKey;
            size_t afterString = pos;
            if (!ParseJsonStringAt(json, pos, objectEnd, &parsedKey, &afterString)) {
                return false;
            }

            if (depth == 1 && parsedKey == key) {
                size_t colonPos = SkipJsonWhitespace(json, afterString, objectEnd);
                if (colonPos < objectEnd && json[colonPos] == ':') {
                    *valueStart = SkipJsonWhitespace(json, colonPos + 1, objectEnd);
                    return true;
                }
            }

            pos = afterString - 1;
            continue;
        }

        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
            if (depth <= 0) break;
        }
    }

    return false;
}

bool ParseJsonBoolAt(const std::string& json, size_t pos, size_t end, bool* value) {
    if (pos + 4 <= end && json.compare(pos, 4, "true") == 0) {
        *value = true;
        return true;
    }
    if (pos + 5 <= end && json.compare(pos, 5, "false") == 0) {
        *value = false;
        return true;
    }
    return false;
}

bool ExtractSelectedSchemeNameFromCfg(const std::string& cfgPath, std::string* schemeName) {
    std::string json;
    if (!ReadWholeFile(cfgPath, &json)) {
        DebugPrint("KMM live reload: failed to read cfg for selected scheme: %s\n", cfgPath.c_str());
        return false;
    }

    size_t controlSchemesKey = json.find("\"ControlSchemes\"");
    if (controlSchemesKey == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes key not found in %s\n", cfgPath.c_str());
        return false;
    }

    size_t arrayStart = json.find('[', controlSchemesKey);
    if (arrayStart == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes array not found in %s\n", cfgPath.c_str());
        return false;
    }

    size_t arrayEnd = FindMatchingJsonToken(json, arrayStart, json.size(), '[', ']');
    if (arrayEnd == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes array is malformed in %s\n", cfgPath.c_str());
        return false;
    }

    for (size_t pos = arrayStart + 1; pos < arrayEnd;) {
        pos = SkipJsonWhitespace(json, pos, arrayEnd);
        if (pos >= arrayEnd) break;
        if (json[pos] == ',') {
            ++pos;
            continue;
        }
        if (json[pos] != '{') {
            ++pos;
            continue;
        }

        size_t objectEnd = FindMatchingJsonToken(json, pos, arrayEnd + 1, '{', '}');
        if (objectEnd == std::string::npos) {
            DebugPrint("KMM live reload: scheme object is malformed in %s\n", cfgPath.c_str());
            return false;
        }

        size_t selectedValuePos = 0;
        bool selected = false;
        if (FindTopLevelJsonKeyValueStart(json, pos, objectEnd, "Selected", &selectedValuePos) &&
            ParseJsonBoolAt(json, selectedValuePos, objectEnd, &selected) &&
            selected) {

            size_t nameValuePos = 0;
            size_t afterName = 0;
            std::string parsedName;
            if (FindTopLevelJsonKeyValueStart(json, pos, objectEnd, "Name", &nameValuePos) &&
                ParseJsonStringAt(json, nameValuePos, objectEnd, &parsedName, &afterName) &&
                !parsedName.empty()) {

                *schemeName = std::move(parsedName);
                return true;
            }
        }

        pos = objectEnd + 1;
    }

    DebugPrint("KMM live reload: no selected scheme found in %s\n", cfgPath.c_str());
    return false;
}

bool ShowSchemeChangedToastUnsafe(HMODULE hdPlayerModule, const std::string& schemeName) {
    uintptr_t base = reinterpret_cast<uintptr_t>(hdPlayerModule);
    uintptr_t globalStatePtrAddress = ModuleAddressFromRva(hdPlayerModule, kKmmGlobalStatePtrRva);
    if (!globalStatePtrAddress) return false;

    uintptr_t kmmState = *reinterpret_cast<uintptr_t*>(globalStatePtrAddress);
    if (!kmmState) {
        DebugPrint("KMM live reload: g_kmm_state (qword_141F35570) is null; toast skipped\n");
        return false;
    }

    uintptr_t qmlObject = *reinterpret_cast<uintptr_t*>(kmmState);
    if (!qmlObject) {
        DebugPrint("KMM live reload: KMM QML object is null; toast skipped\n");
        return false;
    }

    std::vector<int> qtInvokeQVariantMethodSig = {
        0x4c, 0x8b, 0xdc, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00, 0x00,
        0x41, 0x0f, 0x10, 0x00, 0x33, 0xc0, 0x41, 0xb9, 0x02, 0x00,
        0x00, 0x00, 0xf2, 0x41, 0x0f, 0x10, 0x48, 0x10
    };
    uintptr_t invokeMethodAddr = ResolveFunction(
        hdPlayerModule,
        qtInvokeQVariantMethodSig,
        kQtInvokeQVariantMethodRva);
    if (!invokeMethodAddr) {
        DebugPrint("KMM live reload: Qt QVariant invoke helper signature resolution failed; toast skipped\n");
        return false;
    }

    auto qStringFromStdString = reinterpret_cast<QStringFromStdStringFn>(
        ResolveQtCoreExport(kQStringFromStdStringSymbol));
    auto qStringDtor = reinterpret_cast<QStringDtorFn>(
        ResolveQtCoreExport(kQStringDtorSymbol));
    auto qVariantFromQString = reinterpret_cast<QVariantFromQStringFn>(
        ResolveQtCoreExport(kQVariantFromQStringSymbol));
    auto qVariantDtor = reinterpret_cast<QVariantDtorFn>(
        ResolveQtCoreExport(kQVariantDtorSymbol));
    auto invokeMethod = reinterpret_cast<QtInvokeQVariantMethodFn>(invokeMethodAddr);
    if (!qStringFromStdString || !qStringDtor || !qVariantFromQString || !qVariantDtor) {
        DebugPrint("KMM live reload: QtCore QString/QVariant exports could not be resolved; toast skipped\n");
        return false;
    }

    alignas(16) unsigned char qStringStorage[64] = {};
    alignas(16) unsigned char qVariantStorage[64] = {};
    bool qStringConstructed = false;
    bool qVariantConstructed = false;

    qStringFromStdString(qStringStorage, &schemeName);
    qStringConstructed = true;
    qVariantFromQString(qVariantStorage, qStringStorage);
    qVariantConstructed = true;

    QtQVariantInvokeArg arg = {
        reinterpret_cast<void*>(base + kQVariantMetaTypeInterfaceRva),
        "QVariant",
        qVariantStorage
    };

    invokeMethod(qmlObject, "fShowSchemeChangedToast", &arg);

    if (qVariantConstructed) {
        qVariantDtor(qVariantStorage);
    }
    if (qStringConstructed) {
        qStringDtor(qStringStorage);
    }

    return true;
}

bool SetSelectedSchemeAndToastSafely(
    HMODULE hdPlayerModule,
    KmmSetSchemeByNameFn setSchemeByNameFn,
    const std::string& schemeName) {

    __try {
        setSchemeByNameFn(&schemeName);
        ShowSchemeChangedToastUnsafe(hdPlayerModule, schemeName);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("KMM direct scheme switch failed", "The internal SetScheme/toast path raised an exception for this reload request.");
        return false;
    }
}

bool ExtractJsonNumber(const std::string& json, const char* key, double* value) {
    std::string quotedKey = "\"";
    quotedKey += key;
    quotedKey += "\"";

    size_t keyPos = json.find(quotedKey);
    if (keyPos == std::string::npos) return false;

    size_t colonPos = json.find(':', keyPos + quotedKey.size());
    if (colonPos == std::string::npos) return false;

    const char* start = json.c_str() + colonPos + 1;
    char* end = nullptr;
    double parsed = std::strtod(start, &end);
    if (end == start) return false;

    *value = parsed;
    return true;
}

bool ExtractJsonString(const std::string& json, const char* key, std::string* value) {
    std::string quotedKey = "\"";
    quotedKey += key;
    quotedKey += "\"";

    size_t keyPos = json.find(quotedKey);
    if (keyPos == std::string::npos) return false;

    size_t colonPos = json.find(':', keyPos + quotedKey.size());
    if (colonPos == std::string::npos) return false;

    size_t pos = colonPos + 1;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;

    std::string parsed;
    while (pos < json.size()) {
        char ch = json[pos++];
        if (ch == '"') {
            *value = parsed;
            return true;
        }
        if (ch != '\\') {
            parsed.push_back(ch);
            continue;
        }
        if (pos >= json.size()) return false;

        char escaped = json[pos++];
        switch (escaped) {
            case '"': parsed.push_back('"'); break;
            case '\\': parsed.push_back('\\'); break;
            case '/': parsed.push_back('/'); break;
            case 'b': parsed.push_back('\b'); break;
            case 'f': parsed.push_back('\f'); break;
            case 'n': parsed.push_back('\n'); break;
            case 'r': parsed.push_back('\r'); break;
            case 't': parsed.push_back('\t'); break;
            case 'u':
                if (pos + 4 > json.size()) return false;
                parsed.append("\\u");
                parsed.append(json, pos, 4);
                pos += 4;
                break;
            default:
                return false;
        }
    }

    return false;
}

bool ExtractJsonUInt32(const std::string& json, const char* key, uint32_t* value) {
    double numericValue = 0.0;
    if (ExtractJsonNumber(json, key, &numericValue) &&
        numericValue >= 0.0 &&
        numericValue <= 4294967295.0) {

        *value = static_cast<uint32_t>(numericValue);
        return true;
    }

    std::string text;
    if (!ExtractJsonString(json, key, &text)) {
        return false;
    }

    char* end = nullptr;
    unsigned long parsed = std::strtoul(text.c_str(), &end, 0);
    if (end == text.c_str() || *end != '\0' || parsed > 0xFFFFFFFFUL) {
        return false;
    }

    *value = static_cast<uint32_t>(parsed);
    return true;
}

// BlueStacks 5.22.286.1003 / 11.4.2026 (HD-Player.exe, imagebase 0x140000000):
//   imgdOnFrameEnd                = VA 0x140400D90 (RVA 0x400D90)
// The detection re-arm interval is an immediate in `cmp rcx, 30D40h`
// (200000 us = 200 ms) at RVA 0x400E24; the immediate starts at RVA 0x400E27.
constexpr uintptr_t kImgdOnFrameEndRva = 0x400D90;
constexpr size_t kImgdOnFrameEndScanBytes = 0x100;
constexpr size_t kImgdOnFrameEndThrottleCmpOffset = 0x94;
constexpr uint32_t kImgdDetectThrottleDefaultUs = 200000;
constexpr int kImgdDetectThrottleMaxMs = 10000;
uint8_t* gImgdDetectThrottleImmAddress = nullptr;

uint8_t* FindImgdDetectThrottleImmediate() {
    if (gImgdDetectThrottleImmAddress) {
        return gImgdDetectThrottleImmAddress;
    }
    if (!gHdPlayerModuleBase) {
        return nullptr;
    }

    // Locate imgdOnFrameEnd by its prologue, then look for the default
    // 200000 us compare immediate. The compare is the only one in the function.
    const std::vector<int> frameEndSig = {
        0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
        0x4C, 0x8B, 0x00
    };
    uintptr_t frameEnd = FindPattern(gHdPlayerModuleBase, frameEndSig);
    if (frameEnd) {
        uint8_t* code = reinterpret_cast<uint8_t*>(frameEnd);
        for (size_t offset = 0; offset + 7 <= kImgdOnFrameEndScanBytes; ++offset) {
            if (code[offset] != 0x48 || code[offset + 1] != 0x81 ||
                code[offset + 2] != 0xF9) {
                continue;
            }

            uint32_t immediate = 0;
            memcpy(&immediate, code + offset + 3, sizeof(immediate));
            if (immediate == kImgdDetectThrottleDefaultUs) {
                gImgdDetectThrottleImmAddress = code + offset + 3;
                return gImgdDetectThrottleImmAddress;
            }
        }
    }

    // Fallback for builds whose prologue differs from the signature.
    if (!IsRvaInsideModule(gHdPlayerModuleBase, kImgdOnFrameEndRva)) {
        return nullptr;
    }
    uint8_t* cmpHint = reinterpret_cast<uint8_t*>(gHdPlayerModuleBase) +
        kImgdOnFrameEndRva + kImgdOnFrameEndThrottleCmpOffset;
    if (cmpHint[0] == 0x48 && cmpHint[1] == 0x81 && cmpHint[2] == 0xF9) {
        gImgdDetectThrottleImmAddress = cmpHint + 3;
        return gImgdDetectThrottleImmAddress;
    }

    return nullptr;
}

void ApplyImgdDetectThrottleSetting() {
    if (!gHdPlayerModuleBase) {
        return;
    }

    uint8_t* immAddress = FindImgdDetectThrottleImmediate();
    if (!immAddress) {
        DebugPrint(
            "Imgd detect throttle: imgdOnFrameEnd throttle compare was not found; leaving BlueStacks default\n");
        return;
    }

    int throttleMs = std::clamp(gImgdDetectThrottleMs, 0, kImgdDetectThrottleMaxMs);
    uint32_t micros = static_cast<uint32_t>(throttleMs) * 1000u;
    uint32_t currentMicros = 0;
    memcpy(&currentMicros, immAddress, sizeof(currentMicros));
    if (currentMicros == micros) {
        return;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(
            immAddress,
            sizeof(micros),
            PAGE_EXECUTE_READWRITE,
            &oldProtect)) {

        DebugPrint(
            "Imgd detect throttle: VirtualProtect failed (error %lu)\n",
            static_cast<unsigned long>(GetLastError()));
        return;
    }

    memcpy(immAddress, &micros, sizeof(micros));
    DWORD restoreProtect = 0;
    VirtualProtect(immAddress, sizeof(micros), oldProtect, &restoreProtect);
    FlushInstructionCache(GetCurrentProcess(), immAddress, sizeof(micros));

    DebugPrint(
        "Imgd detect throttle set to %d ms (was %lu us)\n",
        throttleMs,
        static_cast<unsigned long>(currentMicros));
}

bool LoadWrapperSettingsFromFile(const std::string& wrapperPath) {
    std::string json;
    if (!ReadWholeFile(wrapperPath, &json)) {
        DebugPrint("Wrapper settings: failed to read %s\n", wrapperPath.c_str());
        return false;
    }

    double rechargeDelayMs = static_cast<double>(kDefaultMOBASkillRechargeDelayMs);
    double edgeThreshold = gMOBASkillEdgeThresholdPercent;
    double maxAimBias = gMOBASkillMaxAimXBiasPercent;
    double aimBiasReferenceLength = gMOBASkillAimBiasReferenceLengthPercent;
    double southReachScale = kMOBASkillDefaultSouthReachScale;
    double northDiagonalCorrection = kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
    double horizontalCorrection = kMOBASkillDefaultHorizontalCorrectionDegrees;
    double shortAimNorthScale = kMOBASkillDefaultShortAimNorthScale;
    double shortAimSouthScale = kMOBASkillDefaultShortAimSouthScale;
    double shortAimNorthFadeEnd = kMOBASkillDefaultShortAimNorthFadeEnd;
    double shortAimSouthFadeEnd = kMOBASkillDefaultShortAimSouthFadeEnd;
    double leftEdge = gMOBASkillLeftEdgeXPercent;
    double rightEdge = gMOBASkillRightEdgeXPercent;
    double debugConsoleEnabled = gDebugConsoleEnabled ? 1.0 : 0.0;
    double customCursorEnabled = gCustomCursorEnabled ? 1.0 : 0.0;
    double imageMarkerProbeEnabled = gImageMarkerProbeEnabled ? 1.0 : 0.0;
    double mobaSkillDebugOutputEnabled = gMOBASkillDebugOutputEnabled ? 1.0 : 0.0;
    double imgdMatchDebugOutputEnabled = gImgdMatchDebugOutputEnabled ? 1.0 : 0.0;
    double imgdColorSlotFallbackEnabled = gImgdColorSlotFallbackEnabled ? 1.0 : 0.0;
    double imgdColorMatchIgnoreAlpha = gImgdColorMatchIgnoreAlpha ? 1.0 : 0.0;
    double imgdMinTextureSize = static_cast<double>(gImgdMinTextureSize);
    double imgdDetectThrottleMs = static_cast<double>(gImgdDetectThrottleMs);
    uint32_t imageMarkerProbeColor = gImageMarkerProbeColor;
    std::string customCursorMousePath = gCustomCursorMousePath;
    std::string customCursorMobaPath = gCustomCursorMobaPath;
    std::string customCursorMobaRightPath = gCustomCursorMobaRightPath;
    std::string customCursorBlankPath = gCustomCursorBlankPath;
    std::string imageMarkerProbeLogPath = gImageMarkerProbeLogPath;
    bool foundAny = false;

    foundAny |= ExtractJsonNumber(json, "gDebugConsoleEnabled", &debugConsoleEnabled);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillRechargeDelayMs", &rechargeDelayMs);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillEdgeThresholdPercent", &edgeThreshold);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillMaxAimXBiasPercent", &maxAimBias);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillAimBiasReferenceLengthPercent", &aimBiasReferenceLength);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillSouthReachScale", &southReachScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillNorthDiagonalCorrectionDegrees", &northDiagonalCorrection);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillHorizontalCorrectionDegrees", &horizontalCorrection);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillShortAimNorthScale", &shortAimNorthScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillShortAimSouthScale", &shortAimSouthScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillShortAimNorthFadeEnd", &shortAimNorthFadeEnd);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillShortAimSouthFadeEnd", &shortAimSouthFadeEnd);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillLeftEdgeXPercent", &leftEdge);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillRightEdgeXPercent", &rightEdge);
    foundAny |= ExtractJsonNumber(json, "gCustomCursorEnabled", &customCursorEnabled);
    foundAny |= ExtractJsonNumber(json, "gImageMarkerProbeEnabled", &imageMarkerProbeEnabled);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillDebugOutputEnabled", &mobaSkillDebugOutputEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdMatchDebugOutputEnabled", &imgdMatchDebugOutputEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdColorSlotFallbackEnabled", &imgdColorSlotFallbackEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdColorMatchIgnoreAlpha", &imgdColorMatchIgnoreAlpha);
    foundAny |= ExtractJsonNumber(json, "gImgdMinTextureSize", &imgdMinTextureSize);
    foundAny |= ExtractJsonNumber(json, "gImgdDetectThrottleMs", &imgdDetectThrottleMs);
    foundAny |= ExtractJsonUInt32(json, "gImageMarkerProbeColor", &imageMarkerProbeColor);
    foundAny |= ExtractJsonString(json, "gCustomCursorMousePath", &customCursorMousePath);
    foundAny |= ExtractJsonString(json, "gCustomCursorMobaPath", &customCursorMobaPath);
    foundAny |= ExtractJsonString(json, "gCustomCursorMobaRightPath", &customCursorMobaRightPath);
    foundAny |= ExtractJsonString(json, "gCustomCursorBlankPath", &customCursorBlankPath);
    foundAny |= ExtractJsonString(json, "gImageMarkerProbeLogPath", &imageMarkerProbeLogPath);

    if (!foundAny) {
        DebugPrint("Wrapper settings: no known settings found in %s, using defaults\n", wrapperPath.c_str());
        return false;
    }

    gMOBASkillRechargeDelayMs.store(std::isfinite(rechargeDelayMs)
        ? static_cast<ULONGLONG>(std::round(ClampDouble(rechargeDelayMs, 0.0, 10000.0)))
        : kDefaultMOBASkillRechargeDelayMs);
    gMOBASkillEdgeThresholdPercent = ClampDouble(edgeThreshold, 1.0, 50.0);
    gMOBASkillMaxAimXBiasPercent = ClampDouble(maxAimBias, 0.0, 30.0);
    gMOBASkillAimBiasReferenceLengthPercent = ClampDouble(aimBiasReferenceLength, 1.0, 100.0);
    gMOBASkillSouthReachScale = std::isfinite(southReachScale) && southReachScale > 0.0
        ? southReachScale : kMOBASkillDefaultSouthReachScale;
    gMOBASkillNorthDiagonalCorrectionDegrees = std::isfinite(northDiagonalCorrection)
        ? ClampDouble(northDiagonalCorrection, -15.0, 15.0) : kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
    gMOBASkillHorizontalCorrectionDegrees = std::isfinite(horizontalCorrection)
        ? ClampDouble(horizontalCorrection, -15.0, 15.0) : kMOBASkillDefaultHorizontalCorrectionDegrees;
    gMOBASkillShortAimNorthScale = std::isfinite(shortAimNorthScale)
        ? ClampDouble(shortAimNorthScale, 1.0, 3.0) : kMOBASkillDefaultShortAimNorthScale;
    gMOBASkillShortAimSouthScale = std::isfinite(shortAimSouthScale)
        ? ClampDouble(shortAimSouthScale, 1.0, 3.0) : kMOBASkillDefaultShortAimSouthScale;
    gMOBASkillShortAimNorthFadeEnd = std::isfinite(shortAimNorthFadeEnd)
        ? ClampDouble(shortAimNorthFadeEnd, 0.0, 100.0) : kMOBASkillDefaultShortAimNorthFadeEnd;
    gMOBASkillShortAimSouthFadeEnd = std::isfinite(shortAimSouthFadeEnd)
        ? ClampDouble(shortAimSouthFadeEnd, 0.0, 100.0) : kMOBASkillDefaultShortAimSouthFadeEnd;
    gMOBASkillLeftEdgeXPercent = ClampDouble(leftEdge, 0.0, 99.0);
    gMOBASkillRightEdgeXPercent = ClampDouble(rightEdge, gMOBASkillLeftEdgeXPercent + 1.0, 100.0);
    gDebugConsoleEnabled = debugConsoleEnabled != 0.0;
    gCustomCursorEnabled = customCursorEnabled != 0.0;
    gMOBASkillDebugOutputEnabled = mobaSkillDebugOutputEnabled != 0.0;
    gImgdMatchDebugOutputEnabled = imgdMatchDebugOutputEnabled != 0.0;
    gImgdColorSlotFallbackEnabled = imgdColorSlotFallbackEnabled != 0.0;
    gImgdColorMatchIgnoreAlpha = imgdColorMatchIgnoreAlpha != 0.0;
    gImgdMinTextureSize = static_cast<int>(ClampDouble(imgdMinTextureSize, 1.0, 64.0));
    gImgdDetectThrottleMs = static_cast<int>(
        ClampDouble(imgdDetectThrottleMs, 0.0, static_cast<double>(kImgdDetectThrottleMaxMs)));
    ApplyImgdDetectThrottleSetting();
    bool previousImageMarkerProbeEnabled = gImageMarkerProbeEnabled;
    uint32_t previousImageMarkerProbeColor = gImageMarkerProbeColor;
    gImageMarkerProbeEnabled = imageMarkerProbeEnabled != 0.0;
    gImageMarkerProbeColor = imageMarkerProbeColor;
    gCustomCursorMousePath = customCursorMousePath;
    gCustomCursorMobaPath = customCursorMobaPath;
    gCustomCursorMobaRightPath = customCursorMobaRightPath;
    gCustomCursorBlankPath = customCursorBlankPath;
    gImageMarkerProbeLogPath = imageMarkerProbeLogPath;
    if (gImageMarkerProbeEnabled != previousImageMarkerProbeEnabled ||
        gImageMarkerProbeColor != previousImageMarkerProbeColor) {

        InterlockedExchange(&gImageMarkerProbeCallLogCount, 0);
        InterlockedExchange(&gImageMarkerProbeMatchLogCount, 0);
        gImageMarkerProbeLastCallLogTick = 0;
    }
    UpdateDebugConsoleVisibility();
    ReloadCustomCursors();

    DebugPrint(
        "Wrapper settings loaded: debugConsole=%d MOBASkill strength=%.2f edgeWidth=%.2f biasRef=%.2f shortNorthScale=%.3f shortSouthScale=%.3f shortNorthFadeEnd=%.2f shortSouthFadeEnd=%.2f anchors=(%.2f, %.2f) customCursor=%d mouse=%s moba=%s mobaRight=%s blank=%s\n",
        static_cast<int>(gDebugConsoleEnabled),
        gMOBASkillMaxAimXBiasPercent,
        gMOBASkillEdgeThresholdPercent,
        gMOBASkillAimBiasReferenceLengthPercent,
        gMOBASkillShortAimNorthScale,
        gMOBASkillShortAimSouthScale,
        gMOBASkillShortAimNorthFadeEnd,
        gMOBASkillShortAimSouthFadeEnd,
        gMOBASkillLeftEdgeXPercent,
        gMOBASkillRightEdgeXPercent,
        static_cast<int>(gCustomCursorEnabled),
        gCustomCursorMousePath.c_str(),
        gCustomCursorMobaPath.c_str(),
        gCustomCursorMobaRightPath.c_str(),
        gCustomCursorBlankPath.c_str());
    DebugPrint(
        "Wrapper debug output: imgdMatch=%d aim=%d imgdMinTexture=%d (effective %d) colorSlotFallback=%d ignoreAlpha=%d imgdThrottle=%dms\n",
        static_cast<int>(gImgdMatchDebugOutputEnabled),
        static_cast<int>(gMOBASkillDebugOutputEnabled),
        gImgdMinTextureSize,
        EffectiveImgdMinTextureSize(),
        static_cast<int>(gImgdColorSlotFallbackEnabled),
        static_cast<int>(gImgdColorMatchIgnoreAlpha),
        gImgdDetectThrottleMs);
    if (gImageMarkerProbeEnabled) {
        DebugPrint(
            "Image marker probe enabled: color=0x%08X log=%s\n",
            gImageMarkerProbeColor,
            GetImageMarkerProbeLogPath().c_str());
        AppendImageMarkerProbeLogLine("=== image marker probe settings loaded ===\n");
    }
    return true;
}

bool LoadWrapperSettings(const std::string& cfgPath) {
    std::string wrapperPath = GetWrapperCfgPath();
    if (GetFileAttributesA(wrapperPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return LoadWrapperSettingsFromFile(wrapperPath);
    }

    DebugPrint(
        "Wrapper settings: %s was not found; falling back to %s\n",
        wrapperPath.c_str(),
        cfgPath.c_str());
    return LoadWrapperSettingsFromFile(cfgPath);
}

bool LoadAndApplyPackageCfgSafely(
    KmmLoadPackageCfgFn loadPackageCfgFn,
    KmmSetActiveCfgFn setActiveCfgFn,
    KmmDestroyCfgFn destroyCfgFn,
    const std::string& packageName) {

    alignas(16) unsigned char cfgStorage[240] = {};
    bool cfgConstructed = false;

    __try {
        loadPackageCfgFn(cfgStorage, &packageName);
        cfgConstructed = true;

        __int64 applyResult = setActiveCfgFn(cfgStorage, 0);
        if (applyResult != 0) {
            DebugPrint(
                "KMM live reload: SetActiveCfg returned %lld for package=%s\n",
                static_cast<long long>(applyResult),
                packageName.c_str());
        }

        destroyCfgFn(cfgStorage);
        cfgConstructed = false;
        return applyResult == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("KMM live cfg apply failed", "The internal cfg load/apply path raised an exception for this reload request.");
        if (cfgConstructed) {
            __try {
                destroyCfgFn(cfgStorage);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                DebugPrint("KMM live reload: cfg cleanup after failed apply also raised an exception\n");
            }
        }

        return false;
    }
}

bool ReloadPackageCfg(HMODULE hdPlayerModule, const std::string& cfgPath, const std::string& packageName) {
    if (GetFileAttributesA(cfgPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        DebugPrint("KMM live reload: cfg file does not exist: %s\n", cfgPath.c_str());
        return false;
    }

    if (!IsRvaInsideModule(hdPlayerModule, kKmmLoadPackageCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmSetActiveCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmDestroyCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmSetSchemeByNameRva) ||
        !IsRvaInsideModule(hdPlayerModule, kQtInvokeQVariantMethodRva) ||
        !IsRvaInsideModule(hdPlayerModule, kQVariantMetaTypeInterfaceRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmGlobalStatePtrRva)) {
        ReportHookResolutionError("KMM live cfg apply", "One or more KMM reload or SetScheme/toast RVAs are outside the HD-Player image.");
        return false;
    }

    if (packageName.empty()) {
        DebugPrint("KMM live reload: package name is empty for %s\n", cfgPath.c_str());
        return false;
    }

    std::vector<int> setSchemeByNameSig = {
        0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x57, 0x41, 0x56, 0x48,
        0x83, 0xec, 0x40, 0x48, 0x8b, 0xd1, 0x48, 0x8d, 0x4c, 0x24,
        0x20, 0xff, 0x15, -1, -1, -1, -1, 0x48, 0x8b, 0x3d,
        -1, -1, -1, -1
    };
    std::vector<int> loadPackageCfgSig = {
        0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x74, 0x24, -1,
        0x57, 0x48, 0x81, 0xec, 0xd0, 0x02, 0x00, 0x00
    };
    std::vector<int> setActiveCfgSig = {
        0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x6c, 0x24, -1,
        0x48, 0x89, 0x74, 0x24, -1, 0x57, 0x48, 0x81, 0xec, 0xe0,
        0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, -1, -1, -1, -1,
        0x48, 0x33, 0xc4, 0x48, 0x89, 0x84, 0x24, -1, -1, -1, -1,
        0x48, 0x8b, 0xf9
    };
    std::vector<int> destroyCfgSig = {
        0x40, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x91,
        0xd8, 0x00, 0x00, 0x00, 0x48, 0x8b, 0xf9, 0x48, 0x83,
        0xfa, 0x10, 0x72, -1, 0x48, 0x8b, 0x89, 0xc0, 0x00,
        0x00, 0x00, 0x48, 0xff, 0xc2, 0x48, 0x81, 0xfa, 0x00,
        0x10, 0x00, 0x00, 0x72, -1, 0x4c, 0x8b, 0x41, 0xf8,
        0x48, 0x83, 0xc2, 0x27, 0x49, 0x2b, 0xc8
    };

    uintptr_t loadPackageCfgAddr = ResolveFunction(hdPlayerModule, loadPackageCfgSig, kKmmLoadPackageCfgRva);
    if (!loadPackageCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "LoadPackageCfg signature resolution failed.");
        return false;
    }

    uintptr_t setActiveCfgAddr = ResolveFunction(hdPlayerModule, setActiveCfgSig, kKmmSetActiveCfgRva);
    if (!setActiveCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "SetActiveCfg signature resolution failed.");
        return false;
    }

    uintptr_t destroyCfgAddr = ResolveFunction(hdPlayerModule, destroyCfgSig, kKmmDestroyCfgRva);
    if (!destroyCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "DestroyCfg signature resolution failed.");
        return false;
    }

    uintptr_t setSchemeByNameAddr = ResolveFunction(hdPlayerModule, setSchemeByNameSig, kKmmSetSchemeByNameRva);
    if (!setSchemeByNameAddr) {
        ReportHookResolutionError("KMM direct scheme switch", "SetScheme signature resolution failed.");
        return false;
    }

    LoadWrapperSettings(cfgPath);

    DebugPrint(
        "KMM live reload: loading and applying package cfg package=%s path=%s\n",
        packageName.c_str(),
        cfgPath.c_str());
    bool applied = LoadAndApplyPackageCfgSafely(
        reinterpret_cast<KmmLoadPackageCfgFn>(loadPackageCfgAddr),
        reinterpret_cast<KmmSetActiveCfgFn>(setActiveCfgAddr),
        reinterpret_cast<KmmDestroyCfgFn>(destroyCfgAddr),
        packageName);
    if (!applied) {
        return false;
    }

    std::string selectedSchemeName;
    if (!ExtractSelectedSchemeNameFromCfg(cfgPath, &selectedSchemeName)) {
        ReportHookResolutionError("KMM direct scheme switch", "The saved cfg did not contain a selected scheme name.");
        return false;
    }

    DebugPrint(
        "KMM live reload: directly selecting scheme package=%s scheme=%s path=%s\n",
        packageName.c_str(),
        selectedSchemeName.c_str(),
        cfgPath.c_str());
    auto setSchemeByNameFn = reinterpret_cast<KmmSetSchemeByNameFn>(setSchemeByNameAddr);
    return SetSelectedSchemeAndToastSafely(hdPlayerModule, setSchemeByNameFn, selectedSchemeName);
}

DWORD WINAPI KmmLiveReloadThread(LPVOID param) {
    HMODULE hdPlayerModule = reinterpret_cast<HMODULE>(param);
    std::vector<ReloadMarkerState> knownReloadMarkers = DiscoverReloadMarkers();

    LoadWrapperSettings(GetBrawlStarsLiveCfgPath());
    DebugPrint("KMM live reload thread started for %s\n", GetLiveUserFilesFolder().c_str());
    DebugPrint("KMM live reload: watching all *.cfg.reload markers\n");

    while (true) {
        std::vector<ReloadMarkerState> currentReloadMarkers = DiscoverReloadMarkers();
        for (const ReloadMarkerState& marker : currentReloadMarkers) {
            const ReloadMarkerState* knownMarker = FindReloadMarkerState(knownReloadMarkers, marker.reloadPath);
            bool editorRequestedReload = knownMarker == nullptr ||
                FileTimesDiffer(knownMarker->writeTime, marker.writeTime);
            if (!editorRequestedReload) {
                continue;
            }

            // Watch only explicit reload request markers, not cfg files.
            // BlueStacks can write cfg files as a side effect of scheme changes.
            RememberEditorSavedCfg(marker.cfgPath, marker.packageName);
            LoadWrapperSettings(marker.cfgPath);
            ReloadPackageCfg(hdPlayerModule, marker.cfgPath, marker.packageName);
            RestoreEditorSavedCfgs();
        }

        knownReloadMarkers = std::move(currentReloadMarkers);
        RestoreEditorSavedCfgs();
        Sleep(250);
    }
}

void LogHookError(const char* step, MH_STATUS status) {
    char buf[256] = {};
    sprintf_s(buf, "BlueStacks dinput8 hook: %s failed with MinHook status %d\n", step, static_cast<int>(status));
    OutputDebugStringA(buf);
    if (gDebugConsoleAttached) {
        printf("%s", buf);
    }
}

DWORD WINAPI MainThread(LPVOID lpReserved) {
    AppendStartupLogLine("MainThread entered");
    if (!LoadWrapperSettings(GetBrawlStarsLiveCfgPath())) {
        UpdateDebugConsoleVisibility();
        ReloadCustomCursors();
    }
    DebugPrint("Config: save from cfg editor to reload Brawl Stars cfg from BlueStacks user file\n");
    DebugPrint("Initial debugConsole %d, MOBASkill compensation strength %.2f, edge threshold %.2f, bias reference length %.2f\n",
        static_cast<int>(gDebugConsoleEnabled),
        gMOBASkillMaxAimXBiasPercent,
        gMOBASkillEdgeThresholdPercent,
        gMOBASkillAimBiasReferenceLengthPercent);

    // Signature for BlueStacks Matcher Prologue
    // BlueStacks 5.22.286.1003 (11.4.2026): Imgd_FindColorMarkerTriangle = VA 0x140406210 (RVA 0x406210).
    // ImgdState layout re-verified for 11.4.2026: indexStream+0x00, colorBuffer+0x08,
    // colorStride+0x1C, componentCount+0x20, componentType+0x24, markerDisabled+0x2A,
    // indexCursor+0x2C, vertexCount+0x30; IndexStream.data+0x00, IndexStream.glIndexType+0x14.
    std::vector<int> sig = { 0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x20, 0x80, 0x79, 0x2a, 0x00 };

    HMODULE hMod = nullptr;
    uintptr_t targetFunc = 0;
    bool matcherResolutionReported = false;

    while (!targetFunc) {
        hMod = GetModuleHandleA("HD-Player.exe");
        if (hMod) {
            targetFunc = FindPattern(hMod, sig);
            if (!targetFunc && !matcherResolutionReported) {
                matcherResolutionReported = true;
                ReportHookResolutionError("Imgd_FindColorMarkerTriangle", "Matcher signature was not found.");
            }
        }

        if (!targetFunc) {
            Sleep(2000);
        }
    }

    if (targetFunc) {
        gHdPlayerModuleBase = hMod;
        ApplyImgdDetectThrottleSetting();
        CreateThread(nullptr, 0, KmmLiveReloadThread, hMod, 0, nullptr);

        MH_STATUS status = MH_Initialize();
        if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
            LogHookError("MH_Initialize", status);
        }

        status = MH_CreateHook((void*)targetFunc, &CustomMatcher, (reinterpret_cast<void**>(&pOriginalMatcher)));
        if (status != MH_OK) {
            LogHookError("MH_CreateHook CustomMatcher", status);
        } else {
            DebugPrint("CustomMatcher hook created at 0x%p\n", reinterpret_cast<void*>(targetFunc));
        }

        HMODULE user32Module = GetModuleHandleA("user32.dll");
        void* setCursorProc = user32Module ? reinterpret_cast<void*>(GetProcAddress(user32Module, "SetCursor")) : nullptr;
        if (!setCursorProc) {
            ReportHookResolutionError("Custom cursor", "user32!SetCursor could not be resolved.");
        } else {
            status = MH_CreateHook(
                setCursorProc,
                &CustomSetCursor,
                reinterpret_cast<void**>(&pOriginalSetCursor));
            if (status != MH_OK) {
                LogHookError("MH_CreateHook CustomSetCursor", status);
            } else {
                DebugPrint(
                    "Custom cursor hook created at 0x%p enabled=%d\n",
                    setCursorProc,
                    static_cast<int>(gCustomCursorEnabled));
            }
        }

        // BlueStacks 5.22.286.1003: the old 28-byte prologue also matches the
        // unrelated sub_140210AB0 (PlrExternalBrowserAd::cancelFitWait), so the
        // signature is extended through the stack-cookie load (wildcarded
        // displacement) and the following `mov rbx, rcx` to stay unique.
        std::vector<int> applyCursorSig = {
            0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74,
            0x24, 0x10, 0x48, 0x89, 0x7c, 0x24, 0x18, 0x55,
            0x48, 0x8d, 0x6c, 0x24, 0xe0, 0x48, 0x81, 0xec,
            0x20, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x05, -1,
            -1, -1, -1, 0x48, 0x33, 0xc4, 0x48, 0x89, 0x45,
            0x10, 0x48, 0x8b, 0xd9
        };
        uintptr_t applyCursorFunc = FindPattern(hMod, applyCursorSig);
        if (!applyCursorFunc) {
            DebugPrint(
                "Custom cursor: applyCursor signature failed; fallback RVA 0x%p disabled\n",
                reinterpret_cast<void*>(kBlueStacksApplyCursorRva));
        }
        if (!applyCursorFunc) {
            ReportHookResolutionError("Custom cursor role detection", "BlueStacks cursor applicator could not be resolved.");
        } else {
            status = MH_CreateHook(
                reinterpret_cast<void*>(applyCursorFunc),
                &CustomBlueStacksApplyCursor,
                reinterpret_cast<void**>(&pOriginalBlueStacksApplyCursor));
            if (status != MH_OK) {
                LogHookError("MH_CreateHook CustomBlueStacksApplyCursor", status);
            } else {
                DebugPrint("Custom cursor role hook created at 0x%p\n", reinterpret_cast<void*>(applyCursorFunc));
            }
        }

        // BlueStacks 5.22.286.1003: ImapMOBASkillComputeAimCoords = VA 0x14046B8B0.
        std::vector<int> aimSig = {
            0x48, 0x8b, 0xc4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
            0x48, 0x8d, 0xa8, -1, -1, -1, -1, 0x48, 0x81, 0xec, 0xa8, 0x01, 0x00, 0x00
        };
        uintptr_t aimFunc = ResolveFunction(hMod, aimSig, kMOBASkillComputeAimCoordsRva);
        if (!aimFunc) {
            ReportHookResolutionError("ImapRtMOBASkill_computeAimCoords", "Signature resolution failed.");
        } else {
            status = MH_CreateHook(
                reinterpret_cast<void*>(aimFunc),
                &CustomMOBASkillComputeAimCoords,
                reinterpret_cast<void**>(&pOriginalMOBASkillComputeAimCoords));
            if (status != MH_OK) {
                LogHookError("MH_CreateHook CustomMOBASkillComputeAimCoords", status);
            } else {
                DebugPrint("MOBASkill aim hook created at 0x%p\n", reinterpret_cast<void*>(aimFunc));
                // Charge-to-aim also depends on this version's key handler and mapper layout.
                const auto base = reinterpret_cast<uintptr_t>(hMod);
                constexpr uint8_t keyEventSignature[] = {
                    0x48, 0x89, 0x5C, 0x24, 0x20, 0x44, 0x89, 0x44, 0x24, 0x18,
                    0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                    0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0xA0, 0, 0, 0
                };
                constexpr uint8_t bindingsHeldSignature[] = {
                    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                    0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20,
                    0x41, 0x56, 0x4C, 0x8B, 0x11, 0x48, 0x8B, 0x69, 0x08, 0x4C, 0x3B, 0xD5
                };
                constexpr uint8_t skillTickSignature[] = {
                    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18,
                    0x48, 0x89, 0x78, 0x20, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xE0, 0, 0, 0,
                    0x0F, 0x29, 0x70, 0xE8, 0x0F, 0x29, 0x78, 0xD8
                };
                auto* keyEvent = reinterpret_cast<void*>(base + kMOBASkillKeyEventRva);
                if (aimFunc == base + kMOBASkillComputeAimCoordsRva
                    && IsRvaInsideModule(hMod, kInputMapperStatePtrRva + sizeof(void*) - 1)
                    && std::memcmp(keyEvent, keyEventSignature, sizeof(keyEventSignature)) == 0) {
                    gInputMapperStatePtr = reinterpret_cast<const uint8_t* const*>(
                        base + kInputMapperStatePtrRva);
                    status = MH_CreateHook(keyEvent, &CustomMOBASkillKeyEvent,
                        reinterpret_cast<void**>(&pOriginalMOBASkillKeyEvent));
                    if (status != MH_OK) {
                        LogHookError("MH_CreateHook CustomMOBASkillKeyEvent", status);
                    } else {
                        auto* bindingsHeld = reinterpret_cast<void*>(base + kImapBindingsHeldRva);
                        if (std::memcmp(bindingsHeld, bindingsHeldSignature, sizeof(bindingsHeldSignature)) == 0) {
                            status = MH_CreateHook(bindingsHeld, &CustomImapBindingsHeld,
                                reinterpret_cast<void**>(&pOriginalImapBindingsHeld));
                            if (status != MH_OK) {
                                LogHookError("MH_CreateHook CustomImapBindingsHeld", status);
                            }
                        } else {
                            DebugPrint("MOBASkill right-click release unavailable for this HD-Player layout.\n");
                        }
                        auto* skillTick = reinterpret_cast<void*>(base + kMOBASkillTickRva);
                        if (pOriginalImapBindingsHeld
                            && std::memcmp(skillTick, skillTickSignature, sizeof(skillTickSignature)) == 0) {
                            status = MH_CreateHook(skillTick, &CustomMOBASkillTick,
                                reinterpret_cast<void**>(&pOriginalMOBASkillTick));
                            if (status != MH_OK) {
                                LogHookError("MH_CreateHook CustomMOBASkillTick", status);
                            }
                        } else {
                            DebugPrint("MOBASkill automatic recharge unavailable for this HD-Player layout.\n");
                        }
                    }
                } else {
                    DebugPrint("MOBASkill charge-to-aim unavailable for this HD-Player layout.\n");
                }
            }
        }

        // Tiny-texture filter: skip CRC tracking for textures below the minimum
        // size so 1-pixel / thin textures cannot participate in image detection.
        std::vector<int> texImage2DSig = {
            0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10,
            0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x41, 0x54, 0x41, 0x55,
            0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x70, 0x45, 0x8b,
            0xe8, 0x4c, 0x8b, 0xa4, 0x24, -1, 0x00, 0x00, 0x00, 0x48, 0x8b,
            0x05, -1, -1, -1, -1
        };
        std::vector<int> texSubImage2DSig = {
            0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10,
            0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20,
            0x41, 0x54, 0x48, 0x83, 0xec, 0x50, 0x41, 0x8b, 0xf0, 0x4c,
            0x8b, 0xa4, 0x24, -1, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x05,
            -1, -1, -1, -1, 0x4c, 0x8b, 0x10
        };
        std::vector<int> compressedTexImage2DSig = {
            0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x6c, 0x24, -1,
            0x48, 0x89, 0x74, 0x24, -1, 0x48, 0x89, 0x7c, 0x24, -1,
            0x41, 0x56, 0x48, 0x83, 0xec, 0x50, 0x41, 0x8b, 0xe8
        };
        std::vector<int> compressedTexSubImage2DSig = {
            0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x6c, 0x24, -1,
            0x48, 0x89, 0x74, 0x24, -1, 0x57, 0x48, 0x83, 0xec, 0x30,
            0x41, 0x8b, 0xf0, 0x48, 0x8b, 0xac, 0x24
        };

        auto installPatternHook = [hMod](
            const char* name,
            const std::vector<int>& pattern,
            void* detour,
            void** original) {
            uintptr_t address = FindPattern(hMod, pattern);
            if (!address) {
                // These hooks are optional diagnostics/mitigations; log instead
                // of blocking startup with the offset-mismatch dialog.
                DebugPrint("%s: signature was not found; feature disabled\n", name);
                return;
            }

            MH_STATUS hookStatus = MH_CreateHook(
                reinterpret_cast<void*>(address),
                detour,
                original);
            if (hookStatus != MH_OK) {
                std::string label = std::string("MH_CreateHook ") + name;
                LogHookError(label.c_str(), hookStatus);
            } else {
                DebugPrint("%s hook created at 0x%p\n", name, reinterpret_cast<void*>(address));
            }
        };

        installPatternHook(
            "imgdOnTexImage2D",
            texImage2DSig,
            reinterpret_cast<void*>(&CustomImgdOnTexImage2D),
            reinterpret_cast<void**>(&pOriginalImgdOnTexImage2D));
        installPatternHook(
            "imgdOnTexSubImage2D",
            texSubImage2DSig,
            reinterpret_cast<void*>(&CustomImgdOnTexSubImage2D),
            reinterpret_cast<void**>(&pOriginalImgdOnTexSubImage2D));
        installPatternHook(
            "imgdOnCompressedTexImage2D",
            compressedTexImage2DSig,
            reinterpret_cast<void*>(&CustomImgdOnCompressedTexImage2D),
            reinterpret_cast<void**>(&pOriginalImgdOnCompressedTexImage2D));
        installPatternHook(
            "imgdOnCompressedTexSubImage2D",
            compressedTexSubImage2DSig,
            reinterpret_cast<void*>(&CustomImgdOnCompressedTexSubImage2D),
            reinterpret_cast<void**>(&pOriginalImgdOnCompressedTexSubImage2D));

        // Capture the TextureCoord triangle for the vertex color diagnostics
        // (section 3c).
        std::vector<int> detectFromVertexDataSig = {
            0x48, 0x89, 0x5C, 0x24, -1, 0x48, 0x89, 0x6C, 0x24, -1,
            0x48, 0x89, 0x74, 0x24, -1, 0x57, 0x48, 0x83, 0xEC, 0x50,
            0x80, 0x79
        };
        installPatternHook(
            "imgdDetectFromVertexData",
            detectFromVertexDataSig,
            reinterpret_cast<void*>(&CustomImgdDetectFromVertexData),
            reinterpret_cast<void**>(&pOriginalImgdDetectFromVertexData));

        // Not hooked: called directly by the diagnostics to fetch the color
        // attribute state (slot 3) of the active detect context.
        std::vector<int> getAttribStateSig = {
            0x89, 0x54, 0x24, -1, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48,
            0x8B, 0xD9, 0xE8
        };
        uintptr_t getAttribStateFunc = FindPattern(hMod, getAttribStateSig);
        if (getAttribStateFunc) {
            pImgdGetVertexAttribState =
                reinterpret_cast<ImgdGetVertexAttribStateFn>(getAttribStateFunc);
            DebugPrint(
                "imgdGetVertexAttribState resolved at 0x%p\n",
                reinterpret_cast<void*>(getAttribStateFunc));
        } else {
            DebugPrint(
                "imgdGetVertexAttribState: signature was not found; IMGD color diagnostics disabled\n");
        }

        // IMGD match descriptor logging. The prologue is shared by several
        // template instantiations, so the signature must run through the full
        // hash loop to stay unique.
        std::vector<int> imgdFindOrAddSig = {
            0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x6c, 0x24, -1,
            0x48, 0x89, 0x74, 0x24, -1, 0x57, 0x41, 0x54, 0x41, 0x55,
            0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x40, 0x49, 0x8b,
            0xd8, 0x4c, 0x8b, 0xfa, 0x4c, 0x8b, 0xe9, 0x4d, 0x8b, 0x50,
            -1, 0x49, 0x83, 0x78, -1, -1, 0x72, -1, 0x4d, 0x8b, 0x00,
            0x48, 0xbf, 0x25, 0x23, 0x22, 0x84, 0xe4, 0x9c, 0xf2, 0xcb,
            0x45, 0x33, 0xe4, 0x45, 0x8b, 0xcc, 0x4d, 0x85, 0xd2, 0x74,
            -1, 0x48, 0xb9, 0xb3, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
            0x00, 0x0f, 0x1f, 0x40, -1, 0x66, 0x66, 0x0f, 0x1f, 0x84,
            0x00, -1, -1, -1, -1, 0x43, 0x0f, 0xb6, 0x04, 0x01, 0x48,
            0x33, 0xf8, 0x48, 0x0f, 0xaf, 0xf9, 0x49, 0xff, 0xc1, 0x4d,
            0x3b, 0xca, 0x72, -1, 0x4c, 0x8b, 0xcf, 0x4c, 0x8b, 0xc3,
            0x48, 0x8d, 0x54, 0x24, -1, 0x49, 0x8b, 0xcd, 0xe8, -1,
            -1, -1, -1, 0x48, 0x8b, 0x44, 0x24, -1, 0x48, 0x85, 0xc0,
            0x74, -1, 0x49, 0x89, 0x07, 0x45, 0x88, 0x67, -1, 0xe9,
            -1, -1, -1, -1, 0x48, 0xb8, 0x55, 0x55, 0x55, 0x55, 0x55,
            0x55, 0x55, 0x05
        };
        installPatternHook(
            "stdUnorderedMapFindOrAdd",
            imgdFindOrAddSig,
            reinterpret_cast<void*>(&CustomStdUnorderedMapFindOrAdd),
            reinterpret_cast<void**>(&pOriginalStdUnorderedMapFindOrAdd));

        status = MH_EnableHook(MH_ALL_HOOKS);
        if (status != MH_OK) {
            LogHookError("MH_EnableHook", status);
        } else {
            DebugPrint("All hooks enabled\n");
        }
    }
    return TRUE;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        AppendStartupLogLine("DLL_PROCESS_ATTACH");
        gWrapperModuleHandle = hModule;
        InitializeCriticalSection(&gDesiredCfgLock);
        gDesiredCfgLockInitialized = true;
        InitializeCriticalSection(&gCustomCursorLock);
        gCustomCursorLockInitialized = true;
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, MainThread, hModule, 0, nullptr);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (lpReserved != nullptr) {
            RestoreEditorSavedCfgsOnProcessDetach();
        }
        if (gCustomCursorLockInitialized) {
            EnterCriticalSection(&gCustomCursorLock);
            DestroyCustomCursorsLocked();
            LeaveCriticalSection(&gCustomCursorLock);
            DeleteCriticalSection(&gCustomCursorLock);
            gCustomCursorLockInitialized = false;
        }
    }
    return TRUE;
}
