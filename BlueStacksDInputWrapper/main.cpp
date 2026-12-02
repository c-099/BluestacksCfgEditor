#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <cstdint>
#include <vector>
#include <psapi.h>
#include <MinHook.h>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdarg>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <intrin.h>
#include <iterator>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#pragma comment(lib, "Shell32.lib")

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
constexpr uint32_t kNoImgdNonzeroAlphaRgb = 0x1000000;
std::atomic<uint32_t> gImgdNonzeroAlphaRgb{kNoImgdNonzeroAlphaRgb};
using ImgdAlternateColors = std::vector<uint32_t>;
std::atomic<std::shared_ptr<const ImgdAlternateColors>> gImgdNonzeroAlphaAlternateColors;
std::atomic<int> gImgdNonzeroAlphaRgbTolerance{0};

// The triangle scan of HD-Player's Imgd color marker matcher, kept byte-for-
// byte compatible with the working runtime behavior of the original patch.
uint8_t ScanImgdMarkerColorStream(
    ImgdState* scanState,
    int mode,
    int p4,
    short* outIdx,
    uint32_t mc,
    void* callerReturnAddress,
    int colorSlot = 3) {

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

    // mc is packed as 0xRRGGBBAA and compared against the first resolved
    // vertex color in each candidate triangle.
    uint8_t t0 = (mc >> 24) & 0xFF, t1 = (mc >> 16) & 0xFF;
    uint8_t t2 = (mc >> 8) & 0xFF,  t3 = mc & 0xFF;
    const bool hasColorOverride = (mc >> 8) == gImgdNonzeroAlphaRgb.load(std::memory_order_relaxed);
    const bool ignoreAlpha = gImgdColorMatchIgnoreAlpha;
    const int rgbTolerance = hasColorOverride
        ? gImgdNonzeroAlphaRgbTolerance.load(std::memory_order_relaxed) : 0;
    const auto alternateColors = hasColorOverride
        ? gImgdNonzeroAlphaAlternateColors.load(std::memory_order_relaxed) : nullptr;

    // Sample each color stream separately so the primary stream cannot
    // suppress a sample from the fallback stream that contains the tint.
    static thread_local ULONGLONG lastColorLog[8] = {};
    ULONGLONG sampleTime = 0;
    if (hasColorOverride && (GetAsyncKeyState('E') & 0x8000)) {
        const ULONGLONG now = GetTickCount64();
        if (now - lastColorLog[colorSlot] >= 125) {
            sampleTime = now;
        }
    }
    uint32_t closestRgba = 0;
    unsigned int closestVertex = 0;
    int closestDelta = 256;
    auto logColorSample = [&](const char* result, uint32_t rgba, unsigned int vertex, int delta) {
        lastColorLog[colorSlot] = sampleTime;
        DebugPrint(
            "IMGD E color: tick=%llu slot=%d target=#%06X tolerance=%d %s rgba=0x%08X alpha=%u delta=%d vertex=%u\n",
            sampleTime, colorSlot, mc >> 8, rgbTolerance, result, rgba, rgba & 0xFF, delta, vertex);
    };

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
        const int redDelta = std::abs(cPtr[0] - t0);
        const int greenDelta = std::abs(cPtr[1] - t1);
        const int blueDelta = std::abs(cPtr[2] - t2);
        const uint32_t vertexRgb = (static_cast<uint32_t>(cPtr[0]) << 16) |
            (static_cast<uint32_t>(cPtr[1]) << 8) | cPtr[2];
        const bool alternateMatches = alternateColors &&
            std::find(alternateColors->begin(), alternateColors->end(), vertexRgb) != alternateColors->end();
        bool colorMatches = (alternateMatches || (redDelta <= rgbTolerance &&
                            greenDelta <= rgbTolerance &&
                            blueDelta <= rgbTolerance)) &&
                            (ignoreAlpha || (hasColorOverride ? cPtr[3] != 0 : cPtr[3] == t3));
        if (sampleTime && (colorMatches || (cPtr[2] > cPtr[0] && cPtr[2] >= cPtr[1]))) {
            const int delta = std::max({redDelta, greenDelta, blueDelta});
            if (colorMatches || delta < closestDelta) {
                closestRgba = (vertexRgb << 8) | cPtr[3];
                closestVertex = v0;
                closestDelta = delta;
            }
            if (colorMatches) {
                logColorSample(alternateMatches ? "match alternate" : "match",
                    closestRgba, closestVertex, closestDelta);
            }
        }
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
    if (sampleTime && closestDelta < 256) {
        logColorSample("miss", closestRgba, closestVertex, closestDelta);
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
            callerReturnAddress,
            slot);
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
constexpr unsigned int kImapShift = 6;
constexpr unsigned int kImapRightButton = 132;
constexpr unsigned int kImapKeyDown = 1;
constexpr unsigned int kImapKeyUp = 2;
constexpr ULONGLONG kDefaultMOBASkillRechargeDelayMs = 100;
constexpr ULONGLONG kMOBASkillCancelDelayMs = 100;
constexpr auto kMOBASkillCancelCenterHold = std::chrono::milliseconds(120);
constexpr int kMOBASkillCancelReturnSteps = 4;
constexpr float kMOBASkillCenteredCancelNudgePercent = 8.0f;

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
using MOBASkillDirectionalEventFn = int64_t (*)(void*, int, void*);
MOBASkillDirectionalEventFn pOriginalMOBASkillMouseEvent = nullptr;
MOBASkillDirectionalEventFn pOriginalMOBASkillGamepadEvent = nullptr;
using TapKeyEventFn = void (*)(void*, unsigned int, unsigned int);
using TapRepeatKeyEventFn = char (*)(void*, unsigned int, unsigned int);
TapKeyEventFn pOriginalTapKeyEvent = nullptr;
TapRepeatKeyEventFn pOriginalTapRepeatKeyEvent = nullptr;
using MoveTouchFn = int64_t (*)(void*, uint64_t, char);
using SkillTouchFn = int64_t (*)(void*);
MoveTouchFn pMoveTouch = nullptr;
void (*pFlushTouches)() = nullptr;
SkillTouchFn pReleaseSkillTouch = nullptr;
SkillTouchFn pSetActiveSkill = nullptr;
uint8_t* gImapTouchPositions = nullptr;
const uint8_t* gImapTouchActive = nullptr;
const void* gMOBASkillVtable = nullptr;
void (*pOriginalMOBASkillTick)(void*) = nullptr;
ImapBindingsHeldFn pOriginalImapBindingsHeld = nullptr;
const uint8_t* const* gInputMapperStatePtr = nullptr;
std::atomic<void*> gCenteredMOBASkill = nullptr;
std::atomic<void*> gCancelCenteredMOBASkill = nullptr;
std::atomic<void*> gSpaceChargeKeyDown = nullptr;
std::atomic<ULONGLONG> gMOBASkillRechargeDelayMs = kDefaultMOBASkillRechargeDelayMs;
std::atomic<void*> gPendingMOBASkillRecharge = nullptr;
std::atomic<ULONGLONG> gMOBASkillRechargeDue = 0;
thread_local const ImapBindings* gReleasedSkillBindings = nullptr;

enum class CancelFollowUpControl { Charge, Tap, TapRepeat };
struct PendingCancelFollowUp {
    void* skill;
    void* control;
    CancelFollowUpControl type;
    unsigned int key;
    int touchId;
    uint64_t packedCenter;
    uint64_t encodedCenter;
    uint64_t encodedStart;
    int returnStep;
    std::chrono::steady_clock::time_point releaseDue;
    ULONGLONG due;
};
// The key callbacks and skill tick run under the mapper's input lock.
PendingCancelFollowUp gCancelFollowUp{};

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

// ImapRtDpad reads left/right, then up/down, from its runtime configuration.
struct DpadInputState {
    unsigned int winner[2]{};
    uint64_t pressOrder = 0;
    std::unordered_map<unsigned int, uint64_t> heldKeys;
    bool keyboardDirectionHeld = false;
    bool straightReversal = false;
    double keyboardTarget[2]{};
};

using DpadKeyEventFn = char (*)(void*, unsigned int, unsigned int);
using DpadDestroyFn = void* (*)(void*, unsigned char);
DpadKeyEventFn pOriginalDpadKeyEvent = nullptr;
DpadDestroyFn pOriginalDpadDestroy = nullptr;
void (*pOriginalDpadTick)(void*) = nullptr;
MoveTouchFn pDpadMoveTouch = nullptr;
void (*pDpadFlushTouches)() = nullptr;
const uint8_t* const* gDpadMapperState = nullptr;
std::atomic<bool> gDpadFullDeflectionEnabled = true;
std::unordered_map<void*, DpadInputState> gDpadInputStates;
SRWLOCK gDpadInputLock = SRWLOCK_INIT;
thread_local const ImapBindings* gSuppressedDpadBindings[2]{};

// Use a Windows lock because the host can load an older MSVC runtime.
struct DpadInputLockGuard {
    DpadInputLockGuard() { AcquireSRWLockExclusive(&gDpadInputLock); }
    ~DpadInputLockGuard() { ReleaseSRWLockExclusive(&gDpadInputLock); }
    DpadInputLockGuard(const DpadInputLockGuard&) = delete;
    DpadInputLockGuard& operator=(const DpadInputLockGuard&) = delete;
};

uint64_t LatestDpadPress(const ImapBindings* direction, const DpadInputState& state) {
    uint64_t latest = 0;
    for (auto* chord = direction->begin; chord != direction->end; ++chord) {
        const ImapBindings singleChord{chord, chord + 1};
        if (!pOriginalImapBindingsHeld(&singleChord)) continue;

        for (auto* key = chord->begin; key != chord->end; ++key) {
            const auto press = state.heldKeys.find(*key);
            if (press != state.heldKeys.end()) latest = std::max(latest, press->second);
        }
    }
    return latest;
}

char CustomDpadKeyEvent(void* runtime, unsigned int eventType, unsigned int key) {
    const auto* config = *reinterpret_cast<const uint8_t* const*>(
        static_cast<const uint8_t*>(runtime) + 0xE0);
    if (!config) return pOriginalDpadKeyEvent(runtime, eventType, key);
    const ImapBindings* directions[] = {
        reinterpret_cast<const ImapBindings*>(config + 0x130),
        reinterpret_cast<const ImapBindings*>(config + 0x148),
        reinterpret_cast<const ImapBindings*>(config + 0x100),
        reinterpret_cast<const ImapBindings*>(config + 0x118),
    };

    struct RestoreSuppression {
        const ImapBindings* previous[2]{gSuppressedDpadBindings[0], gSuppressedDpadBindings[1]};
        ~RestoreSuppression() {
            gSuppressedDpadBindings[0] = previous[0];
            gSuppressedDpadBindings[1] = previous[1];
        }
    } restore;
    {
        // Native dispatch has already updated the physical key state.
        DpadInputLockGuard lock;
        auto& state = gDpadInputStates[runtime];
        if (eventType == kImapKeyUp) state.heldKeys.erase(key);
        if (eventType == kImapKeyDown && !state.heldKeys.contains(key)) {
            state.heldKeys.emplace(key, ++state.pressOrder);
        }

        state.keyboardDirectionHeld = false;
        for (unsigned int axis = 0; axis < 2; ++axis) {
            const auto* first = directions[axis * 2];
            const auto* second = directions[axis * 2 + 1];
            const bool firstHeld = pOriginalImapBindingsHeld(first) != 0;
            const bool secondHeld = pOriginalImapBindingsHeld(second) != 0;
            state.keyboardDirectionHeld |= firstHeld || secondHeld;
            auto& winner = state.winner[axis];
            gSuppressedDpadBindings[axis] = nullptr;
            if (firstHeld != secondHeld) {
                winner = secondHeld;
            } else if (firstHeld) {
                const auto firstPress = LatestDpadPress(first, state);
                const auto secondPress = LatestDpadPress(second, state);
                if (firstPress != secondPress) winner = secondPress > firstPress;
                gSuppressedDpadBindings[axis] = winner ? first : second;
            }
        }
    }
    const char result = pOriginalDpadKeyEvent(runtime, eventType, key);
    if (pOriginalDpadTick) {
        // Only record a target when a direction key drives this control.
        const bool directionEvent = std::any_of(std::begin(directions), std::end(directions),
            [key](const ImapBindings* direction) {
                return std::any_of(direction->begin, direction->end, [key](const ImapBinding& chord) {
                    return std::find(chord.begin, chord.end, key) != chord.end;
                });
            });
        if (directionEvent) {
            DpadInputLockGuard lock;
            const auto state = gDpadInputStates.find(runtime);
            if (state != gDpadInputStates.end()) {
                const auto* target = reinterpret_cast<const double*>(static_cast<const uint8_t*>(runtime) + 0x108);
                if (!state->second.keyboardDirectionHeld
                    || !std::equal(target, target + 2, state->second.keyboardTarget)) {
                    state->second.straightReversal = false;
                }
                std::copy_n(target, 2, state->second.keyboardTarget);
            }
        }
    }
    return result;
}

void* CustomDpadDestroy(void* runtime, unsigned char flags) {
    {
        DpadInputLockGuard lock;
        gDpadInputStates.erase(runtime);
    }
    return pOriginalDpadDestroy(runtime, flags);
}

double DpadYScale(const uint8_t* mapper) {
    if (!mapper) return 0.0;
    const int orientation = *reinterpret_cast<const int*>(mapper + 0x134);
    const int width = *reinterpret_cast<const int*>(mapper + 0x138);
    const int height = *reinterpret_cast<const int*>(mapper + 0x13C);
    if (width <= 0 || height <= 0) return 0.0;
    return orientation == 1 || orientation == 3
        ? static_cast<double>(height) / width : static_cast<double>(width) / height;
}

bool MoveDpadWithFullDeflection(void* runtime) {
    auto* bytes = static_cast<uint8_t*>(runtime);
    // Let the native tick handle activation, pending release, and inactive touches.
    auto& phase = *reinterpret_cast<int*>(bytes + 0xD8);
    if (phase != 3 || bytes[0x138] || *reinterpret_cast<int*>(bytes + 0xF0) < 0) return false;
    const auto* target = reinterpret_cast<const double*>(bytes + 0x108);
    const double yScale = DpadYScale(*gDpadMapperState);
    if (yScale <= 0.0) return false;
    const auto* config = *reinterpret_cast<const uint8_t* const*>(bytes + 0xE0);
    if (!config) return false;
    const double speed = *reinterpret_cast<const double*>(config + 0x1D0);
    const auto* center = reinterpret_cast<const double*>(bytes + 0xC8);
    auto* current = reinterpret_cast<double*>(bytes + 0xF8);
    const double targetX = target[0] - center[0];
    const double targetY = (target[1] - center[1]) / yScale;
    const double currentX = current[0] - center[0];
    const double currentY = (current[1] - center[1]) / yScale;
    const double radius = std::hypot(targetX, targetY);
    if (!(radius > 0.01 && speed > 0.0 && std::isfinite(radius) && std::isfinite(speed))) return false;

    const double currentAngle = std::atan2(currentY, currentX);
    const double targetAngle = std::atan2(targetY, targetX);
    const double delta = std::remainder(targetAngle - currentAngle, 2.0 * std::numbers::pi);
    bool straightReversal;
    {
        DpadInputLockGuard lock;
        const auto state = gDpadInputStates.find(runtime);
        if (state == gDpadInputStates.end() || !state->second.keyboardDirectionHeld
            || !std::equal(target, target + 2, state->second.keyboardTarget)) return false;

        // Keep the straight path for the entire reversal, including after crossing center.
        const bool cardinalTarget = std::min(std::abs(targetX), std::abs(targetY)) < 0.01;
        const bool opposite = std::hypot(currentX, currentY) > 0.01
            && std::numbers::pi - std::abs(delta) < 0.01;
        state->second.straightReversal |= cardinalTarget && opposite;
        straightReversal = state->second.straightReversal;
    }
    const double travelPerTick = speed * 0.016;
    bool arrived;
    if (straightReversal) {
        const double distance = std::hypot(target[0] - current[0], target[1] - current[1]);
        const double reversalStep = 3.0 * travelPerTick;
        arrived = distance <= reversalStep;
        const double fraction = arrived ? 1.0 : reversalStep / distance;
        current[0] = std::lerp(current[0], target[0], fraction);
        current[1] = std::lerp(current[1], target[1], fraction);
    } else {
        if (std::hypot(currentX, currentY) <= 0.01) return false;
        const double angleStep = travelPerTick / radius;
        arrived = std::abs(delta) <= angleStep;
        const double angle = currentAngle + std::clamp(delta, -angleStep, angleStep);
        current[0] = arrived ? target[0] : center[0] + radius * std::cos(angle);
        current[1] = arrived ? target[1] : center[1] + radius * std::sin(angle) * yScale;
    }
    const float position[2]{static_cast<float>(current[0]), static_cast<float>(current[1])};
    pDpadMoveTouch(bytes + 0xE8, std::bit_cast<uint64_t>(position), 0);
    pDpadFlushTouches();
    *reinterpret_cast<int64_t*>(bytes + 8) = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (arrived) phase = 4;
    return true;
}

void CustomDpadTick(void* runtime) {
    if (gDpadFullDeflectionEnabled.load(std::memory_order_relaxed) && MoveDpadWithFullDeflection(runtime)) return;
    pOriginalDpadTick(runtime);
}

char CustomImapBindingsHeld(const ImapBindings* bindings) {
    if (gReleasedSkillBindings && bindings == gReleasedSkillBindings) return 0;
    if (bindings == gSuppressedDpadBindings[0] || bindings == gSuppressedDpadBindings[1]) return 0;
    return pOriginalImapBindingsHeld(bindings);
}
constexpr uintptr_t kBlueStacksApplyCursorRva = 0x1024F0;
constexpr double kMOBASkillScreenPercentMax = 100.0;
// Lateral aim bias is calibrated at this aim-vector length (screen percent).
// Shorter and longer aim vectors scale the bias so the angular correction stays
// roughly constant instead of shrinking as the aim line grows.
constexpr double kMOBASkillDefaultNorthXReachScale = 1.46;
double gMOBASkillNorthXReachScale = kMOBASkillDefaultNorthXReachScale;
constexpr double kMOBASkillDefaultNorthYReachScale = 1.55;
double gMOBASkillNorthYReachScale = kMOBASkillDefaultNorthYReachScale;
constexpr double kMOBASkillDefaultSouthXReachScale = 1.46;
double gMOBASkillSouthXReachScale = kMOBASkillDefaultSouthXReachScale;
constexpr double kMOBASkillDefaultSouthYReachScale = 1.674;
double gMOBASkillSouthYReachScale = kMOBASkillDefaultSouthYReachScale;
constexpr double kMOBASkillDefaultNorthDiagonalCorrectionDegrees = 2.0;
double gMOBASkillNorthDiagonalCorrectionDegrees = kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
struct MOBASkillNorthRotationRamp {
    double startAngle = 0.0;
    double endAngle = 90.0;
};
MOBASkillNorthRotationRamp gMOBASkillNorthRotationRamp;
constexpr double kMOBASkillDefaultSouthCorrectionDegrees = 4.0;
double gMOBASkillSouthCorrectionDegrees = kMOBASkillDefaultSouthCorrectionDegrees;







double gMOBASkillEdgeThresholdPercent = 35.0;
double gMOBASkillMaxAimXBiasPercent = 1.5;
constexpr double kMOBASkillDefaultEdgeRotationStrength = 0.5;
double gMOBASkillEdgeRotationStrength = kMOBASkillDefaultEdgeRotationStrength;
constexpr double kMOBASkillDefaultEdgeRotationReferenceLength = 12.0;
double gMOBASkillEdgeRotationReferenceLength = kMOBASkillDefaultEdgeRotationReferenceLength;
constexpr double kMOBASkillDefaultEdgeNearNorthRotationDegrees = 0.5;
double gMOBASkillEdgeNearNorthRotationDegrees = kMOBASkillDefaultEdgeNearNorthRotationDegrees;
DWORD gMOBASkillLastDebugPrintTick = 0;
double gMOBASkillLeftEdgeXPercent = 11.2;
double gMOBASkillRightEdgeXPercent = 88.8;
bool gMOBASkillDebugOutputEnabled = true;
bool gImgdMatchDebugOutputEnabled = false;
int gImgdMinTextureSize = 64;
int gImgdDetectThrottleMs = 50;
bool gImgdNajiaFullTextureCrcEnabled = true;
HMODULE gHdPlayerModuleBase = nullptr;
bool gDebugConsoleEnabled = true;
std::atomic<bool> gSuppressEmulatorMouseWheel = false;
using BlueStacksMouseInputFn = char (__fastcall*)(HWND, unsigned int, const void*, int);
BlueStacksMouseInputFn pOriginalBlueStacksMouseInput = nullptr;

char __fastcall CustomBlueStacksMouseInput(HWND window, unsigned int eventType, const void* position, int delta) {
    constexpr unsigned int kMouseWheelEvent = 14;
    // Qt GUI wheel handling occurs before this emulator input callback.
    if (eventType == kMouseWheelEvent && gSuppressEmulatorMouseWheel.load()) {
        return 0;
    }
    return pOriginalBlueStacksMouseInput(window, eventType, position, delta);
}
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
// original math runs, apply rotation, directional X/Y reach, and horizontal
// edge compensation.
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
    if (gCancelCenteredMOBASkill.load() == skillRuntime
        || (gCenteredMOBASkill.load() == skillRuntime && GetSpaceChargeBindings(skillRuntime))) {
        const bool canceling = gCancelCenteredMOBASkill.load() == skillRuntime;
        const auto* skill = static_cast<const uint8_t*>(skillRuntime);
        *outAimX = canceling ? *reinterpret_cast<const double*>(skill + 0x110) : originXPercent;
        if (outAimY) {
            *outAimY = canceling ? *reinterpret_cast<const double*>(skill + 0x118) : originYPercent;
        }
        return;
    }
    double aimDeltaXPercent = originalAimX - originXPercent;
    double aimDeltaYPercent = originalAimY - originYPercent;
    // Measure the original stick displacement in screen percent, with zero degrees at north.
    const double xSquared = aimDeltaXPercent * aimDeltaXPercent;
    const double lengthSquared = xSquared + aimDeltaYPercent * aimDeltaYPercent;
    const double aimLengthPercent = std::sqrt(lengthSquared);
    constexpr double radiansPerDegree = 3.14159265358979323846 / 180.0;
    double aimAzimuthDeg = std::atan2(aimDeltaXPercent, -aimDeltaYPercent) / radiansPerDegree;
    // skillRuntime +0xD8 is the current character/control X position
    // in screen percent. The compute function already uses it as the mouse
    // delta center, so this is the safest edge-distance signal available here.
    double characterXPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xD8);
    double characterYPercent = *reinterpret_cast<double*>(
        reinterpret_cast<uint8_t*>(skillRuntime) + 0xE0);

    if (characterXPercent < 0.0 || characterXPercent > kMOBASkillScreenPercentMax) return;	

    const double azimuth = std::abs(aimAzimuthDeg);
    const auto& northRamp = gMOBASkillNorthRotationRamp;
    // Blend axis reach from north to south using the original heading.
    const double southWeight = SmoothStep(0.0, 180.0, azimuth);
    const double yReachScale = std::lerp(gMOBASkillNorthYReachScale, gMOBASkillSouthYReachScale, southWeight);
    const double xReachScale = std::lerp(gMOBASkillNorthXReachScale, gMOBASkillSouthXReachScale, southWeight);
    // Each calibration maps a short drag to a target reach before axis scaling.
    // SmoothStep holds the side calibration for all headings beyond 90 degrees.
    struct DragCalibration {
        double fullBoostLength;
        double targetLength;
        double fadeEnd;
    };
    constexpr DragCalibration north{1.00, 2.74, 10.59};
    constexpr DragCalibration diagonal{1.07, 2.30, 7.95};
    constexpr DragCalibration sideDrag{0.69, 1.71, 6.88};
    const bool nearNorth = azimuth <= 45.0;
    const auto& from = nearNorth ? north : diagonal;
    const auto& to = nearNorth ? diagonal : sideDrag;
    const double blend = nearNorth ? SmoothStep(0.0, 45.0, azimuth) : SmoothStep(45.0, 90.0, azimuth);
    const double fullBoostLength = std::lerp(from.fullBoostLength, to.fullBoostLength, blend);
    const double targetLength = std::lerp(from.targetLength, to.targetLength, blend);
    const double boostFadeEnd = std::lerp(from.fadeEnd, to.fadeEnd, blend);

    // Extra reach peaks at the calibrated drag and fades with longer drags and southerly aim.
    const double boostWeight = SmoothStep(0.0, fullBoostLength, aimLengthPercent)
        * (1.0 - SmoothStep(fullBoostLength, boostFadeEnd, aimLengthPercent))
        * (1.0 - SmoothStep(90.0, 180.0, azimuth));
    const double reachBoost = (targetLength - fullBoostLength) * boostWeight;
    const double boostScale = aimLengthPercent > 0.0 ? 1.0 + reachBoost / aimLengthPercent : 1.0;
    // Character X selects the screen edge and how far into its correction zone we are.
    double unscaledXBias = 0.0;
    double closeness = 0.0;
    double leftEdgeEnd = gMOBASkillLeftEdgeXPercent + gMOBASkillEdgeThresholdPercent;
    double rightEdgeStart = gMOBASkillRightEdgeXPercent - gMOBASkillEdgeThresholdPercent;

    if (characterXPercent < leftEdgeEnd) {
        closeness = (leftEdgeEnd - characterXPercent) /
            gMOBASkillEdgeThresholdPercent;
        closeness = ClampDouble(closeness, 0.0, 1.0);
        unscaledXBias = -(closeness * gMOBASkillMaxAimXBiasPercent);
    } else if (characterXPercent > rightEdgeStart) {
        closeness = (characterXPercent - rightEdgeStart) /
            gMOBASkillEdgeThresholdPercent;
        closeness = ClampDouble(closeness, 0.0, 1.0);
        unscaledXBias = closeness * gMOBASkillMaxAimXBiasPercent;
    }

    const double edgeLengthScale = std::min(aimLengthPercent / gMOBASkillEdgeRotationReferenceLength, 1.0);
    const double edgeRotationWeight = std::min(std::abs(unscaledXBias), 1.0) * edgeLengthScale;
    // Increase both edge rotation terms smoothly from normal strength at horizontal
    // aim to double strength at due south.
    const double southEdgeGain = 1.0 + SmoothStep(90.0, 180.0, azimuth);
    const double edgeRotationScale = 1.0 + gMOBASkillEdgeRotationStrength * edgeRotationWeight * southEdgeGain;
    // dx squared / length squared is sin²(azimuth). The edge turn peaks at both
    // vertical headings and vanishes for horizontal aim.
    const double horizontalWeight = lengthSquared > 0.0 ? xSquared / lengthSquared : 0.0;
    const double edgeAngleWeight = 1.0 - horizontalWeight * horizontalWeight * horizontalWeight;
    const double edgeVerticalRotationDeg = outAimY
        ? std::copysign(gMOBASkillEdgeNearNorthRotationDegrees * edgeRotationWeight * edgeAngleWeight * southEdgeGain,
                        unscaledXBias)
        : 0.0;
    double baseRotationDeg = 0.0;
    double appliedRotationDeg = 0.0;
    double correctedDeltaX = aimDeltaXPercent;
    double correctedDeltaY = aimDeltaYPercent;
    double scaledDeltaX = correctedDeltaX;
    double scaledDeltaY = correctedDeltaY;
    if (outAimY) {
        double rotationDegrees;
        if (azimuth <= 90.0) {
            // The northern turn peaks inside the configured ramp, weighted toward its far end.
            const double northRampProgress = SmoothStep(northRamp.startAngle, northRamp.endAngle, azimuth);
            const double lateNorthGain = 1.0 + 0.9 * northRampProgress * northRampProgress * northRampProgress;
            const double northRotationWeight = 4.0 * northRampProgress * (1.0 - northRampProgress) * lateNorthGain;
            rotationDegrees = northRotationWeight * gMOBASkillNorthDiagonalCorrectionDegrees;
        } else {
            // Blend the southern fade with sin²(2 * azimuth), which peaks on the diagonals.
            const double diagonalWeight = 4.0 * horizontalWeight * (1.0 - horizontalWeight);
            const double southFadeProgress = (azimuth - 45.0) / (180.0 - 45.0);
            const double southFadeWeight = (1.0 - SmoothStep(45.0, 180.0, azimuth))
                * (1.0 - 0.35 * southFadeProgress * southFadeProgress);
            const double southDirectionWeight = 1.0 - 2.0 * SmoothStep(60.0, 120.0, azimuth);
            const double southRotationWeight = southDirectionWeight
                * std::lerp(southFadeWeight, diagonalWeight, 0.40);
            rotationDegrees = southRotationWeight * gMOBASkillSouthCorrectionDegrees;
        }
        // Mirror the base turn across the vertical axis, then apply the screen-edge adjustment.
        const double side = std::copysign(1.0, aimDeltaXPercent);
        baseRotationDeg = side * rotationDegrees;
        appliedRotationDeg = baseRotationDeg * edgeRotationScale + edgeVerticalRotationDeg;
        if (appliedRotationDeg != 0.0) {
            const double rotation = appliedRotationDeg * radiansPerDegree;
            const double cosRotation = std::cos(rotation);
            const double sinRotation = std::sin(rotation);
            correctedDeltaX = aimDeltaXPercent * cosRotation - aimDeltaYPercent * sinRotation;
            correctedDeltaY = aimDeltaXPercent * sinRotation + aimDeltaYPercent * cosRotation;
        }
        // Scale the rotated axes separately, then apply the radial boost about the stick origin.
        scaledDeltaX = correctedDeltaX * xReachScale;
        scaledDeltaY = correctedDeltaY * yReachScale;
        *outAimX = originXPercent + scaledDeltaX * boostScale;
        *outAimY = originYPercent + scaledDeltaY * boostScale;
    }

    DWORD now = GetTickCount64();
    if (gMOBASkillDebugOutputEnabled && now - gMOBASkillLastDebugPrintTick >= 100) {
        gMOBASkillLastDebugPrintTick = now;
        const double finalAzimuthDeg = outAimY
            ? std::atan2(*outAimX - originXPercent, originYPercent - *outAimY) / radiansPerDegree
            : aimAzimuthDeg;
        const double netRotationDeg = std::remainder(finalAzimuthDeg - aimAzimuthDeg, 360.0);
        DebugPrint( 
             "MOBASkill pos=(%.2f, %.2f) origin=(%.2f, %.2f) aimDelta=(%.2f, %.2f) edgeZones = (% .2f.. % .2f, % .2f.. % .2f) aim = (% .2f, % .2f)->(% .2f, % .2f) xBias = % .2f aimLen = % .2f azimuthDeg = % .2f reachScaleXY = (%.2f, %.2f) reachBoost = %.2f southRotationSetting = %.2f appliedRotationDeg = %.3f netRotationDeg = %.3f\n"
             "  correctionDeltaXY rotation=(%+.4g, %+.4g) reachScale=(%+.4g, %+.4g)"
             " closeBoost=(%+.4g, %+.4g) edgeBias=(%+.4g, 0) total=(%+.4g, %+.4g)"
             " northRotationSetting=%.3g northRamp=(%.3g..%.3g) boostScaleXY=(%.4g, %.4g)\n"
             "  edgeCloseness=%.4g maxXBias=%.4g unscaledXBias=%+.4g edgeRotationWeight=%.4g"
             " edgeRotationStrength=%.4g edgeRotationScale=%.4g baseRotationDeg=%+.4g"
             " edgeAddedRotationDeg=%+.4g edgeNearNorthSetting=%.4g"
             " edgeVerticalRotationDeg=%+.4g edgeAngleWeight=%.4g"
             " edgeLengthRef=%.4g edgeLengthScale=%.4g finalAzimuthDeg=%+.5g\n\n",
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
            0.0,
            aimLengthPercent,
            aimAzimuthDeg,
            outAimY ? xReachScale : 1.0,
            outAimY ? yReachScale : 1.0,
            outAimY ? reachBoost : 0.0,
            gMOBASkillSouthCorrectionDegrees,
            appliedRotationDeg,
            netRotationDeg,
            correctedDeltaX - aimDeltaXPercent,
            correctedDeltaY - aimDeltaYPercent,
            scaledDeltaX - correctedDeltaX,
            scaledDeltaY - correctedDeltaY,
            outAimY ? scaledDeltaX * (boostScale - 1.0) : 0.0,
            outAimY ? scaledDeltaY * (boostScale - 1.0) : 0.0,
            0.0,
            *outAimX - originalAimX,
            outAimY ? *outAimY - originalAimY : 0.0,
            gMOBASkillNorthDiagonalCorrectionDegrees,
            northRamp.startAngle,
            northRamp.endAngle,
            outAimY ? boostScale : 1.0,
            outAimY ? boostScale : 1.0,
            closeness,
            gMOBASkillMaxAimXBiasPercent,
            unscaledXBias,
            edgeRotationWeight,
            gMOBASkillEdgeRotationStrength,
            edgeRotationScale,
            baseRotationDeg,
            appliedRotationDeg - baseRotationDeg,
            gMOBASkillEdgeNearNorthRotationDegrees,
            edgeVerticalRotationDeg,
            edgeAngleWeight,
            gMOBASkillEdgeRotationReferenceLength,
            edgeLengthScale,
            finalAzimuthDeg);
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

        // The delay starts after the native touch-up has finished.
        const auto now = GetTickCount64();
        const auto delay = gMOBASkillRechargeDelayMs.load();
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
        const ImapBindings rightOnly{activate->begin, activate->begin + 1};
        if (pOriginalImapBindingsHeld(&spaceOnly) && !pOriginalImapBindingsHeld(&rightOnly)) {
            gCenteredMOBASkill.store(runtime);
            pOriginalMOBASkillKeyEvent(runtime, kImapKeyDown, kImapSpace);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill charge input", "Could not start the next charge.");
    }
}

int64_t CustomMOBASkillMouseEvent(void* runtime, int eventType, void* eventData) {
    if (gCancelCenteredMOBASkill.load() == runtime) return 0;
    return pOriginalMOBASkillMouseEvent(runtime, eventType, eventData);
}

int64_t CustomMOBASkillGamepadEvent(void* runtime, int eventType, void* eventData) {
    if (gCancelCenteredMOBASkill.load() == runtime) return 0;
    return pOriginalMOBASkillGamepadEvent(runtime, eventType, eventData);
}

uint64_t ReadImapTouchPosition(int touchId) {
    uint64_t position;
    std::memcpy(&position, gImapTouchPositions + touchId * sizeof(position), sizeof(position));
    return position;
}

void SetCancelTouchPosition(int touchId, uint64_t position) {
    std::memcpy(gImapTouchPositions + touchId * sizeof(position), &position, sizeof(position));
}

uint64_t InterpolateImapTouchPosition(uint64_t start, uint64_t center, double progress) {
    const auto x = std::lround(std::lerp(static_cast<double>(static_cast<uint32_t>(start)),
        static_cast<double>(static_cast<uint32_t>(center)), progress));
    const auto y = std::lround(std::lerp(static_cast<double>(start >> 32),
        static_cast<double>(center >> 32), progress));
    return static_cast<uint64_t>(x) | (static_cast<uint64_t>(y) << 32);
}

uint64_t ClampCancelReturnStart(uint64_t position, uint64_t center) {
    constexpr int32_t released = 0x7FFFFFFF;
    constexpr int32_t screenEdge = 0x7FFF;
    const auto x = static_cast<int32_t>(position);
    const auto y = static_cast<int32_t>(position >> 32);
    if (x == released || y == released) return center;

    // Aim compensation can exceed the screen bounds. Begin the return at the
    // visible edge so an off-screen aim does not turn into a snap to center.
    const auto boundedX = static_cast<uint64_t>(std::clamp(x, int32_t{0}, screenEdge));
    const auto boundedY = static_cast<uint64_t>(std::clamp(y, int32_t{0}, screenEdge));
    return boundedX | (boundedY << 32);
}

bool CenterAimedMOBASkillForCancel(void* control, CancelFollowUpControl type, unsigned int key) {
    if (!gMOBASkillVtable || !pOriginalMOBASkillTick || gCancelCenteredMOBASkill.load()) return false;
    __try {
        const auto* mapper = *gInputMapperStatePtr;
        if (!mapper) return false;
        auto* skill = *reinterpret_cast<uint8_t* const*>(mapper + 0x178);
        if (!skill || *reinterpret_cast<const void* const*>(skill) != gMOBASkillVtable) {
            return false;
        }
        const bool centeredCharge = gCenteredMOBASkill.load() == skill;
        if (centeredCharge && key != kImapShift) return false;

        const auto state = *reinterpret_cast<const int*>(skill + 0x130);
        const auto touchId = *reinterpret_cast<const int*>(skill + 0x108);
        // A button-up can leave the shot pending until the next skill tick.
        if ((state != 1 && state != 2 && state != 3) || touchId < 0 || touchId >= 16
            || !gImapTouchActive[touchId]
            || (key == kImapSpace && type != CancelFollowUpControl::Charge
                && GetSpaceChargeBindings(skill))) {
            return false;
        }

        float center[] = {
            static_cast<float>(*reinterpret_cast<const double*>(skill + 0xC8)),
            static_cast<float>(*reinterpret_cast<const double*>(skill + 0xD0)),
        };
        if (!std::isfinite(center[0]) || !std::isfinite(center[1])
            || center[0] < 0.0f || center[0] > 100.0f
            || center[1] < 0.0f || center[1] > 100.0f) {
            return false;
        }

        uint64_t packedCenter;
        std::memcpy(&packedCenter, center, sizeof(packedCenter));
        const auto lastPosition = ReadImapTouchPosition(touchId);
        *reinterpret_cast<double*>(skill + 0x110) = center[0];
        *reinterpret_cast<double*>(skill + 0x118) = center[1];
        *reinterpret_cast<double*>(skill + 0x138) = center[0];
        *reinterpret_cast<double*>(skill + 0x140) = center[1];
        gCancelCenteredMOBASkill.store(skill);
        pMoveTouch(skill + 0x100, packedCenter, 0);
        const auto encodedCenter = ReadImapTouchPosition(touchId);
        auto encodedStart = ClampCancelReturnStart(lastPosition, encodedCenter);
        if (centeredCharge) {
            // Move toward the interior so the nudge is visible even near a screen edge.
            const float direction = center[0] < 50.0f ? 1.0f : -1.0f;
            const float nudge[] = {center[0] + direction * kMOBASkillCenteredCancelNudgePercent, center[1]};
            uint64_t packedNudge;
            std::memcpy(&packedNudge, nudge, sizeof(packedNudge));
            pMoveTouch(skill + 0x100, packedNudge, 0);
            encodedStart = ClampCancelReturnStart(ReadImapTouchPosition(touchId), encodedCenter);
            gCenteredMOBASkill.store(nullptr);
        }
        SetCancelTouchPosition(touchId, encodedStart);
        gCancelFollowUp = {skill, control, type, key, touchId, packedCenter, encodedCenter,
            encodedStart, 0, {}, 0};
        if (centeredCharge) pFlushTouches();
        if (gMOBASkillDebugOutputEnabled) {
            DebugPrint("MOBASkill %s cancel: touch=%d center=(%.3f, %.3f)\n",
                key == kImapShift ? "Shift" : "Space", touchId, center[0], center[1]);
            if (!centeredCharge && encodedStart != lastPosition) {
                DebugPrint("MOBASkill Space cancel: bounded return start touch=%d (%d,%d) to (%u,%u)\n",
                    touchId, static_cast<int32_t>(lastPosition), static_cast<int32_t>(lastPosition >> 32),
                    static_cast<unsigned int>(encodedStart), static_cast<unsigned int>(encodedStart >> 32));
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gCancelCenteredMOBASkill.store(nullptr);
        ReportHookResolutionError("MOBASkill Space cancel", "Could not recenter the skill touch.");
        return false;
    }
}

bool DeferTapAfterCancel(void* runtime, unsigned int eventType, unsigned int key, CancelFollowUpControl type) {
    const bool supportedKey = key == kImapSpace || (key == kImapShift && type == CancelFollowUpControl::TapRepeat);
    if (!supportedKey || !gMOBASkillVtable || !pOriginalMOBASkillTick) return false;
    if (eventType == kImapKeyUp && gCancelFollowUp.control == runtime && gCancelFollowUp.key == key) {
        gCancelFollowUp.control = nullptr;
        return true;
    }
    if (eventType != kImapKeyDown) return false;

    const auto* control = static_cast<const uint8_t*>(runtime);
    const auto configOffset = type == CancelFollowUpControl::Tap ? 0xE0 : 0xD8;
    const auto* config = *reinterpret_cast<const uint8_t* const*>(control + configOffset);
    if (!config) return false;
    const auto* bindings = reinterpret_cast<const ImapBindings*>(config + 0x100);
    for (auto* binding = bindings->begin; binding != bindings->end; ++binding) {
        if (binding->begin && binding->end == binding->begin + 1 && *binding->begin == key) {
            const auto* mapper = *gInputMapperStatePtr;
            if (!mapper) return false;
            const auto* begin = *reinterpret_cast<void* const* const*>(mapper + 0xB0);
            const auto* end = *reinterpret_cast<void* const* const*>(mapper + 0xB8);
            if (gCancelFollowUp.skill) {
                if (std::find(begin, end, gCancelFollowUp.skill) != end) return true;
                gCancelCenteredMOBASkill.store(nullptr);
                gCancelFollowUp = {};
            }
            const auto* active = *reinterpret_cast<const uint8_t* const*>(mapper + 0x178);
            if (key == kImapSpace && active && *reinterpret_cast<const void* const*>(active) == gMOBASkillVtable
                && gCenteredMOBASkill.load() != active) {
                // A scheme with a Space charge takes precedence over a duplicate Space Tap.
                for (auto it = begin; it != end; ++it) {
                    if (*reinterpret_cast<const void* const*>(*it) == gMOBASkillVtable
                        && GetSpaceChargeBindings(*it)) return true;
                }
            }
            return CenterAimedMOBASkillForCancel(runtime, type, key);
        }
    }
    return false;
}

bool TryDeferTapAfterCancel(void* runtime, unsigned int eventType, unsigned int key, CancelFollowUpControl type) {
    __try {
        return DeferTapAfterCancel(runtime, eventType, key, type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill cancel", "Could not read the tap binding.");
        return false;
    }
}

void CustomTapKeyEvent(void* runtime, unsigned int eventType, unsigned int key) {
    if (!TryDeferTapAfterCancel(runtime, eventType, key, CancelFollowUpControl::Tap)) {
        pOriginalTapKeyEvent(runtime, eventType, key);
    }
}

char CustomTapRepeatKeyEvent(void* runtime, unsigned int eventType, unsigned int key) {
    if (TryDeferTapAfterCancel(runtime, eventType, key, CancelFollowUpControl::TapRepeat)) return 0;
    return pOriginalTapRepeatKeyEvent(runtime, eventType, key);
}

void ResumeInputAfterCancel(void* runtime) {
    if (gCancelFollowUp.skill != runtime || GetTickCount64() < gCancelFollowUp.due) return;
    const auto pending = gCancelFollowUp;
    gCancelFollowUp = {};
    if (!pending.control) return;
    const auto* mapper = *gInputMapperStatePtr;
    if (!mapper || *reinterpret_cast<void* const*>(mapper + 0x178)) return;

    const ImapBinding key{&pending.key, &pending.key + 1, &pending.key + 1};
    const ImapBindings keyOnly{&key, &key + 1};
    if (!pOriginalImapBindingsHeld(&keyOnly)) return;

    const auto* begin = *reinterpret_cast<void* const* const*>(mapper + 0xB0);
    const auto* end = *reinterpret_cast<void* const* const*>(mapper + 0xB8);
    if (std::find(begin, end, pending.control) == end) return;

    switch (pending.type) {
    case CancelFollowUpControl::Charge:
        if (GetSpaceChargeBindings(pending.control)) {
            gCenteredMOBASkill.store(pending.control);
            pOriginalMOBASkillKeyEvent(pending.control, kImapKeyDown, pending.key);
        }
        break;
    case CancelFollowUpControl::Tap:
        pOriginalTapKeyEvent(pending.control, kImapKeyDown, pending.key);
        break;
    case CancelFollowUpControl::TapRepeat:
        pOriginalTapRepeatKeyEvent(pending.control, kImapKeyDown, pending.key);
        break;
    }
}

void CustomMOBASkillTick(void* runtime) {
    __try {
        if (gCancelCenteredMOBASkill.load() == runtime) {
            const auto* mapper = *gInputMapperStatePtr;
            auto* skill = static_cast<uint8_t*>(runtime);
            const auto touchId = *reinterpret_cast<const int*>(skill + 0x108);
            if (mapper && *reinterpret_cast<void* const*>(mapper + 0x178) == runtime
                && touchId == gCancelFollowUp.touchId && gImapTouchActive[touchId]) {
                if (gCancelFollowUp.returnStep < kMOBASkillCancelReturnSteps) {
                    const double t = static_cast<double>(++gCancelFollowUp.returnStep)
                        / kMOBASkillCancelReturnSteps;
                    const auto position = InterpolateImapTouchPosition(gCancelFollowUp.encodedStart,
                        gCancelFollowUp.encodedCenter, t * t * (3.0 - 2.0 * t));
                    pMoveTouch(skill + 0x100, gCancelFollowUp.packedCenter, 0);
                    SetCancelTouchPosition(touchId, position);
                    pFlushTouches();
                    if (gCancelFollowUp.returnStep == kMOBASkillCancelReturnSteps) {
                        gCancelFollowUp.releaseDue =
                            std::chrono::steady_clock::now() + kMOBASkillCancelCenterHold;
                        if (gMOBASkillDebugOutputEnabled) {
                            DebugPrint("MOBASkill Space cancel: sent center for touch=%d (%u,%u)\n",
                                touchId, static_cast<unsigned int>(position),
                                static_cast<unsigned int>(position >> 32));
                        }
                    }
                    return;
                }
                const auto lastPosition = *reinterpret_cast<const uint64_t*>(skill + 0x100);
                if (lastPosition != gCancelFollowUp.packedCenter
                    || ReadImapTouchPosition(touchId) != gCancelFollowUp.encodedCenter) {
                    pMoveTouch(skill + 0x100, gCancelFollowUp.packedCenter, 0);
                    SetCancelTouchPosition(touchId, gCancelFollowUp.encodedCenter);
                    pFlushTouches();
                    gCancelFollowUp.releaseDue = std::chrono::steady_clock::now() + kMOBASkillCancelCenterHold;
                    if (gMOBASkillDebugOutputEnabled) {
                        DebugPrint("MOBASkill Space cancel: corrected touch drift for touch=%d\n", touchId);
                    }
                    return;
                }
                if (std::chrono::steady_clock::now() < gCancelFollowUp.releaseDue) return;
                pReleaseSkillTouch(runtime);
                pSetActiveSkill(nullptr);
                gCancelCenteredMOBASkill.store(nullptr);
                if (gMOBASkillDebugOutputEnabled) {
                    const auto released = ReadImapTouchPosition(touchId);
                    DebugPrint("MOBASkill Space cancel: release slot touch=%d (%u,%u)\n",
                        touchId, static_cast<unsigned int>(released),
                        static_cast<unsigned int>(released >> 32));
                }
                gCancelFollowUp.due = GetTickCount64() + kMOBASkillCancelDelayMs;
                if (!gCancelFollowUp.control) gCancelFollowUp = {};
                return;
            }
            gCancelCenteredMOBASkill.store(nullptr);
            gCancelFollowUp = {};
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gCancelCenteredMOBASkill.store(nullptr);
        gCancelFollowUp = {};
        ReportHookResolutionError("MOBASkill Space cancel", "Could not release the centered skill touch.");
    }
    pOriginalMOBASkillTick(runtime);
    __try {
        ResumeInputAfterCancel(runtime);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill cancel", "Could not resume the held control.");
    }
    TryRechargeMOBASkill(runtime);
}

int CustomMOBASkillKeyEvent(void* runtime, unsigned int eventType, unsigned int key) {
    bool startAiming = false;
    const ImapBindings* releasedBindings = nullptr;
    __try {
        const auto* activate = (key == kImapSpace || key == kImapRightButton)
            ? GetSpaceChargeBindings(runtime) : nullptr;
        if (gCancelCenteredMOBASkill.load() == runtime && (key != kImapSpace || !activate)) return 0;
        if (activate && pOriginalImapBindingsHeld) {
            const auto state = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(runtime) + 0x130);
            const bool charging = state == 1 || state == 2 || state == 5;
            if (key == kImapSpace) {
                if (eventType == kImapKeyUp) {
                    if (gCancelFollowUp.control == runtime) gCancelFollowUp.control = nullptr;
                    void* pendingRuntime = runtime;
                    gPendingMOBASkillRecharge.compare_exchange_strong(pendingRuntime, nullptr);
                    void* pressedRuntime = runtime;
                    if (!gSpaceChargeKeyDown.compare_exchange_strong(pressedRuntime, nullptr)
                        || !charging || gCenteredMOBASkill.load() != runtime) {
                        return 0;
                    }
                    gCenteredMOBASkill.store(nullptr);
                    releasedBindings = activate;
                } else {
                    if (gSpaceChargeKeyDown.exchange(runtime) == runtime) return 0;
                    if (gCancelCenteredMOBASkill.load() == runtime) return 0;
                    if (CenterAimedMOBASkillForCancel(runtime, CancelFollowUpControl::Charge, key)) return 0;
                    if (state != 0 && state != 3) return 0;
                    const ImapBindings rightOnly{activate->begin, activate->begin + 1};
                    if (pOriginalImapBindingsHeld(&rightOnly)) return 0;
                    gCenteredMOBASkill.store(runtime);
                }
            } else if (eventType == kImapKeyUp) {
                // A right-button release belongs to a mouse-aimed touch.
                if (charging && gCenteredMOBASkill.load() == runtime) return 0;
                releasedBindings = activate;
                const ImapBindings spaceOnly{activate->begin + 1, activate->end};
                if (pOriginalMOBASkillTick && (state == 1 || state == 2)
                    && pOriginalImapBindingsHeld(&spaceOnly)) {
                    gMOBASkillRechargeDue.store(0);
                    gPendingMOBASkillRecharge.store(runtime);
                }
            } else {
                void* pendingRuntime = runtime;
                gPendingMOBASkillRecharge.compare_exchange_strong(pendingRuntime, nullptr);
                void* centeredRuntime = runtime;
                startAiming = gCenteredMOBASkill.compare_exchange_strong(centeredRuntime, nullptr)
                    && charging;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("MOBASkill charge input", "Could not read the skill binding.");
    }

    // End the touch on its controlling button's release, even if the other binding is held.
    const auto* previousReleasedBindings = gReleasedSkillBindings;
    int result;
    __try {
        if (releasedBindings) gReleasedSkillBindings = releasedBindings;
        result = pOriginalMOBASkillKeyEvent(runtime, eventType, key);
    } __finally {
        gReleasedSkillBindings = previousReleasedBindings;
    }
    if (releasedBindings && key == kImapRightButton) TryRechargeMOBASkill(runtime);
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

constexpr char kDefaultImgdCustomTextureResolutions[] = "430x766";
using ImgdTextureResolutions = std::vector<std::pair<unsigned int, unsigned int>>;
std::atomic<std::shared_ptr<const ImgdTextureResolutions>> gImgdCustomTextureResolutions;
unsigned int gImgdAtlasSize = 2048;

bool ShouldSkipImgdTexture(unsigned int width, unsigned int height) {
    if (width == height && (width == 2048 || width == 4096)) {
        return width != gImgdAtlasSize;
    }
    auto resolutions = gImgdCustomTextureResolutions.load();
    return std::find(resolutions->begin(), resolutions->end(), std::pair{width, height}) == resolutions->end();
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

std::atomic<int> gImgdNajiaPredictionMs{25};

// Work in the same screen percentages that the (Najia) origin expression
// consumes. TextureCoord is an atlas coordinate and stays untouched.
void UpdateNajiaScreenOrigin(void* map, void* descriptor, int predictionMs) {
    struct Track {
        void* map;
        void* descriptor;
        ULONGLONG time;
        double rawX, rawY;
        double filteredX, filteredY;
        double velocityX, velocityY;
    };
    static thread_local Track track{};
    auto* position = reinterpret_cast<double*>(static_cast<uint8_t*>(descriptor) + 0x88);
    const double x = position[0];
    const double y = position[1];
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x > 100 || y < 0 || y > 100 ||
        (x == 0 && y == 0)) {
        track = {};
        return;
    }

    const ULONGLONG now = GetTickCount64();
    const ULONGLONG elapsed = now - track.time;
    if (track.map != map || track.descriptor != descriptor || elapsed > 350 ||
        std::hypot(x - track.rawX, y - track.rawY) > 12.0) {
        track = {map, descriptor, now, x, y, x, y, 0.0, 0.0};
        return;
    }
    if (elapsed == 0) {
        return;
    }

    const double dt = static_cast<double>(elapsed);
    const double weight = dt / (dt + 20.0);
    track.filteredX = std::lerp(track.filteredX, x, weight);
    track.filteredY = std::lerp(track.filteredY, y, weight);
    track.velocityX = std::lerp(track.velocityX, (x - track.rawX) / dt, weight);
    track.velocityY = std::lerp(track.velocityY, (y - track.rawY) / dt, weight);
    track.rawX = x;
    track.rawY = y;
    track.time = now;

    // Bound the corrected origin relative to the actual sample so noisy
    // detections cannot pull it far from the visible marker.
    double offsetX = track.filteredX + track.velocityX * predictionMs - x;
    double offsetY = track.filteredY + track.velocityY * predictionMs - y;
    const double offset = std::hypot(offsetX, offsetY);
    if (offset > 2.0) {
        offsetX *= 2.0 / offset;
        offsetY *= 2.0 / offset;
    }
    position[0] = std::clamp(x + offsetX, 0.0, 100.0);
    position[1] = std::clamp(y + offsetY, 0.0, 100.0);
    if (gImgdMatchDebugOutputEnabled) {
        DebugPrint("IMGD Najia origin: raw=(%.3f, %.3f) corrected=(%.3f, %.3f) sample=%llu ms lead=%d ms\n",
            x, y, position[0], position[1], elapsed, predictionMs);
    }
}

int64_t __fastcall CustomStdUnorderedMapFindOrAdd(void* map, int64_t scratch, void* descriptor) {
    void* returnAddress = _ReturnAddress();
    const int najiaPredictionMs = gImgdNajiaPredictionMs.load(std::memory_order_relaxed);

    if ((gImgdMatchDebugOutputEnabled || najiaPredictionMs > 0) && gHdPlayerModuleBase && descriptor) {
        uintptr_t expectedReturnAddress =
            reinterpret_cast<uintptr_t>(gHdPlayerModuleBase) + kImgdMatchDescriptorCallSiteRva;
        if (reinterpret_cast<uintptr_t>(returnAddress) == expectedReturnAddress) {
            __try {
                ImgdDescriptorMatchInfo info = {};
                if (ReadImgdDescriptorMatchInfo(descriptor, &info)) {
                    if (najiaPredictionMs > 0 && strcmp(info.imageId, "Najia") == 0) {
                        UpdateNajiaScreenOrigin(map, descriptor, najiaPredictionMs);
                    }
                    if (gImgdMatchDebugOutputEnabled && info.detectColor) {
                        // DetectColor images only match when this exact vertex
                        // color is present, so the cfg value is the found color.
                        DebugPrint(
                            "IMGD match imageId=%s crc=0x%08X color=0x%08X detectColor=1\n",
                            info.imageId[0] ? info.imageId : "<empty>",
                            info.textureCrc,
                            info.matchColor);
                    } else if (gImgdMatchDebugOutputEnabled) {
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

std::string_view TrimImgdSetting(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
        return {};
    }
    return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

unsigned int ParseImgdPositiveNumber(std::string_view text) {
    text = TrimImgdSetting(text);
    if (text.empty()) {
        return 0;
    }
    unsigned int value = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end ? value : 0;
}

ImgdAlternateColors ParseImgdAlternateColors(std::string_view text) {
    ImgdAlternateColors colors;
    while (!text.empty()) {
        const auto comma = text.find(',');
        auto color = TrimImgdSetting(text.substr(0, comma));
        int base = 10;
        if (color.starts_with("0x") || color.starts_with("0X")) {
            color.remove_prefix(2);
            base = 16;
        } else if (color.starts_with('#')) {
            color.remove_prefix(1);
            base = 16;
        }
        if (!color.empty()) {
            uint32_t rgb = 0;
            const auto end = color.data() + color.size();
            const auto parsed = std::from_chars(color.data(), end, rgb, base);
            if (parsed.ec == std::errc{} && parsed.ptr == end && rgb < kNoImgdNonzeroAlphaRgb) {
                colors.push_back(rgb);
            }
        }
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    return colors;
}

void SetImgdCustomTextureResolutions(std::string_view setting) {
    auto resolutions = std::make_shared<ImgdTextureResolutions>();
    while (!setting.empty()) {
        const auto separator = setting.find(',');
        const auto resolution = setting.substr(0, separator);
        const auto axis = resolution.find_first_of("xX");
        if (axis != std::string_view::npos) {
            const unsigned int width = ParseImgdPositiveNumber(resolution.substr(0, axis));
            const unsigned int height = ParseImgdPositiveNumber(resolution.substr(axis + 1));
            if (width && height && !(width == height && (width == 2048 || width == 4096))) {
                resolutions->emplace_back(width, height);
            }
        }
        if (separator == std::string_view::npos) {
            break;
        }
        setting.remove_prefix(separator + 1);
    }
    gImgdCustomTextureResolutions.store(std::move(resolutions));
}

struct ImgdRamSetting {
    unsigned int ramMb = 0;
    std::string source;
};

ImgdRamSetting ReadImgdInstanceRam(const std::string& confPath) {
    std::string instance;
    constexpr std::wstring_view instanceOption = L"--instance";
    constexpr std::wstring_view instancePrefix = L"--instance=";
    int count = 0;
    if (auto args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) {
            std::wstring_view argument = args[i];
            std::wstring_view name;
            if (argument == instanceOption && i + 1 < count) {
                name = args[i + 1];
            } else if (argument.starts_with(instancePrefix)) {
                name = argument.substr(instancePrefix.size());
            }
            if (!name.empty()) {
                const int nameLength = static_cast<int>(name.size());
                const int utf8Length = WideCharToMultiByte(
                    CP_UTF8, 0, name.data(), nameLength, nullptr, 0, nullptr, nullptr);
                if (utf8Length > 0) {
                    instance.resize(utf8Length);
                    WideCharToMultiByte(
                        CP_UTF8, 0, name.data(), nameLength, instance.data(), utf8Length, nullptr, nullptr);
                }
                break;
            }
        }
        LocalFree(args);
    }

    const std::string instanceKey = "bst.instance." + instance + ".ram";
    ImgdRamSetting defaultRam;
    ImgdRamSetting singleInstanceRam;
    int configuredInstances = 0;
    std::ifstream conf(confPath);
    if (!conf) {
        return {0, "configuration could not be opened"};
    }
    for (std::string line; std::getline(conf, line);) {
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const auto key = TrimImgdSetting(std::string_view(line).substr(0, equals));
        auto value = TrimImgdSetting(std::string_view(line).substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        const unsigned int ramMb = ParseImgdPositiveNumber(value);
        if (!ramMb) {
            continue;
        }
        if (!instance.empty() && key == instanceKey) {
            return {ramMb, instanceKey};
        }
        if (key == "bst.fresh_cpu_ram") {
            defaultRam = {ramMb, std::string(key)};
        } else if (key.starts_with("bst.instance.") && key.ends_with(".ram")) {
            singleInstanceRam = {ramMb, std::string(key)};
            ++configuredInstances;
        }
    }
    if (instance.empty() && configuredInstances == 1) {
        return singleInstanceRam;
    }
    return defaultRam.ramMb ? defaultRam : ImgdRamSetting{0, "no usable RAM setting found"};
}

void ApplyImgdNajiaFullTextureCrcSetting() {
    if (!gHdPlayerModuleBase) {
        return;
    }

    // HD-Player 5.22.286.1003, imgdUpdateTextureCRC. When the Brawl Stars
    // flag is set, the dump-package length decides whether to apply the
    // atlas-size filter. Jump directly to the existing full CRC calculation.
    constexpr uintptr_t gateRva = 0x4026F9;
    constexpr size_t branchOffset = 14;
    constexpr uint8_t conditionalJump = 0x75;
    constexpr uint8_t unconditionalJump = 0xEB;
    constexpr uint8_t gateBytes[] = {
        0x80, 0xB8, 0x80, 0x00, 0x00, 0x00, 0x00, 0x74, 0x21,
        0x48, 0x83, 0x78, 0x70, 0x00, conditionalJump, 0x1A,
        0x81, 0xFE, 0x00, 0x08, 0x00, 0x00, 0x75, 0x06, 0x3B, 0xFE,
        0x74, 0x0E, 0xEB, 0x1A, 0x81, 0xFE, 0x00, 0x10, 0x00, 0x00,
        0x75, 0x12, 0x3B, 0xFE, 0x75, 0x0E, 0x48, 0x63, 0xD3
    };
    auto* gate = reinterpret_cast<uint8_t*>(gHdPlayerModuleBase) + gateRva;
    if (!IsRvaInsideModule(gHdPlayerModuleBase, gateRva + sizeof(gateBytes) - 1) ||
        memcmp(gate, gateBytes, branchOffset) != 0 ||
        memcmp(gate + branchOffset + 1, gateBytes + branchOffset + 1,
               sizeof(gateBytes) - branchOffset - 1) != 0 ||
        (gate[branchOffset] != conditionalJump && gate[branchOffset] != unconditionalJump)) {
        DebugPrint("Najia full texture CRC: unsupported HD-Player code layout\n");
        return;
    }

    uint8_t* branch = gate + branchOffset;
    const uint8_t desired = gImgdNajiaFullTextureCrcEnabled ? unconditionalJump : conditionalJump;
    if (*branch == desired) {
        return;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(branch, 1, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        DebugPrint("Najia full texture CRC: VirtualProtect failed (error %lu)\n", GetLastError());
        return;
    }

    // Both jumps use the same displacement, so only the opcode changes.
    *reinterpret_cast<volatile uint8_t*>(branch) = desired;
    FlushInstructionCache(GetCurrentProcess(), branch, 1);
    DWORD previousProtect = 0;
    if (!VirtualProtect(branch, 1, oldProtect, &previousProtect)) {
        DebugPrint("Najia full texture CRC: failed to restore page protection (error %lu)\n", GetLastError());
    }
    DebugPrint("Najia full texture CRC %s\n", gImgdNajiaFullTextureCrcEnabled ? "enabled" : "disabled");
}

bool LoadWrapperSettingsFromFile(const std::string& wrapperPath, bool startup = false) {
    std::string json;
    if (!ReadWholeFile(wrapperPath, &json)) {
        DebugPrint("Wrapper settings: failed to read %s\n", wrapperPath.c_str());
        return false;
    }

    double rechargeDelayMs = static_cast<double>(kDefaultMOBASkillRechargeDelayMs);
    double edgeThreshold = gMOBASkillEdgeThresholdPercent;
    double maxAimBias = gMOBASkillMaxAimXBiasPercent;
    double edgeRotationStrength = kMOBASkillDefaultEdgeRotationStrength;
    double edgeRotationReferenceLength = kMOBASkillDefaultEdgeRotationReferenceLength;
    double edgeNearNorthRotationDegrees = kMOBASkillDefaultEdgeNearNorthRotationDegrees;
    double northXReachScale = kMOBASkillDefaultNorthXReachScale;
    double northYReachScale = kMOBASkillDefaultNorthYReachScale;
    double southXReachScale = kMOBASkillDefaultSouthXReachScale;
    double southYReachScale = kMOBASkillDefaultSouthYReachScale;
    double northDiagonalCorrection = kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
    MOBASkillNorthRotationRamp northRamp;
    double southCorrectionDegrees = kMOBASkillDefaultSouthCorrectionDegrees;
    double leftEdge = gMOBASkillLeftEdgeXPercent;
    double rightEdge = gMOBASkillRightEdgeXPercent;
    double debugConsoleEnabled = gDebugConsoleEnabled ? 1.0 : 0.0;
    double suppressEmulatorMouseWheel = 0.0;
    double customCursorEnabled = gCustomCursorEnabled ? 1.0 : 0.0;
    double imageMarkerProbeEnabled = gImageMarkerProbeEnabled ? 1.0 : 0.0;
    double mobaSkillDebugOutputEnabled = gMOBASkillDebugOutputEnabled ? 1.0 : 0.0;
    double imgdMatchDebugOutputEnabled = gImgdMatchDebugOutputEnabled ? 1.0 : 0.0;
    double imgdColorSlotFallbackEnabled = gImgdColorSlotFallbackEnabled ? 1.0 : 0.0;
    double imgdColorMatchIgnoreAlpha = gImgdColorMatchIgnoreAlpha ? 1.0 : 0.0;
    uint32_t imgdNonzeroAlphaRgb = kNoImgdNonzeroAlphaRgb;
    ImgdAlternateColors imgdAlternateColors;
    uint32_t imgdNonzeroAlphaRgbTolerance = 0;
    double imgdMinTextureSize = static_cast<double>(gImgdMinTextureSize);
    double imgdDetectThrottleMs = static_cast<double>(gImgdDetectThrottleMs);
    double imgdNajiaFullTextureCrcEnabled = 1.0;
    double imgdNajiaPredictionMs = 25.0;
    std::string imgdCustomTextureResolutions = kDefaultImgdCustomTextureResolutions;
    uint32_t imageMarkerProbeColor = gImageMarkerProbeColor;
    std::string customCursorMousePath = gCustomCursorMousePath;
    std::string customCursorMobaPath = gCustomCursorMobaPath;
    std::string customCursorMobaRightPath = gCustomCursorMobaRightPath;
    std::string customCursorBlankPath = gCustomCursorBlankPath;
    std::string imageMarkerProbeLogPath = gImageMarkerProbeLogPath;
    bool foundAny = false;

    foundAny |= ExtractJsonNumber(json, "gDebugConsoleEnabled", &debugConsoleEnabled);
    double dpadFullDeflectionEnabled = 1.0;
    foundAny |= ExtractJsonNumber(json, "gDpadFullDeflectionEnabled", &dpadFullDeflectionEnabled);
    gDpadFullDeflectionEnabled.store(dpadFullDeflectionEnabled != 0.0, std::memory_order_relaxed);
    foundAny |= ExtractJsonNumber(json, "gSuppressEmulatorMouseWheel", &suppressEmulatorMouseWheel);
    gSuppressEmulatorMouseWheel.store(suppressEmulatorMouseWheel != 0.0);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillRechargeDelayMs", &rechargeDelayMs);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillEdgeThresholdPercent", &edgeThreshold);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillMaxAimXBiasPercent", &maxAimBias);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillEdgeRotationStrength", &edgeRotationStrength);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillEdgeRotationReferenceLength", &edgeRotationReferenceLength);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillEdgeNearNorthRotationDegrees", &edgeNearNorthRotationDegrees);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillNorthXReachScale", &northXReachScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillNorthYReachScale", &northYReachScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillSouthXReachScale", &southXReachScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillSouthYReachScale", &southYReachScale);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillNorthDiagonalCorrectionDegrees", &northDiagonalCorrection);
    const bool foundNorthStart = ExtractJsonNumber(json, "gMOBASkillNorthRampStartAngle", &northRamp.startAngle);
    const bool foundNorthEnd = ExtractJsonNumber(json, "gMOBASkillNorthRampEndAngle", &northRamp.endAngle);
    foundAny |= foundNorthStart || foundNorthEnd;
    foundAny |= ExtractJsonNumber(json, "gMOBASkillSouthCorrectionDegrees", &southCorrectionDegrees);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillLeftEdgeXPercent", &leftEdge);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillRightEdgeXPercent", &rightEdge);
    foundAny |= ExtractJsonNumber(json, "gCustomCursorEnabled", &customCursorEnabled);
    foundAny |= ExtractJsonNumber(json, "gImageMarkerProbeEnabled", &imageMarkerProbeEnabled);
    foundAny |= ExtractJsonNumber(json, "gMOBASkillDebugOutputEnabled", &mobaSkillDebugOutputEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdMatchDebugOutputEnabled", &imgdMatchDebugOutputEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdColorSlotFallbackEnabled", &imgdColorSlotFallbackEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdColorMatchIgnoreAlpha", &imgdColorMatchIgnoreAlpha);
    foundAny |= ExtractJsonUInt32(json, "gImgdNonzeroAlphaRgb", &imgdNonzeroAlphaRgb);
    std::string imgdAlternateColorText;
    uint32_t legacyAlternateRgb = kNoImgdNonzeroAlphaRgb;
    if (ExtractJsonString(json, "gImgdNonzeroAlphaAlternateRgb", &imgdAlternateColorText)) {
        imgdAlternateColors = ParseImgdAlternateColors(imgdAlternateColorText);
        foundAny = true;
    } else if (ExtractJsonUInt32(json, "gImgdNonzeroAlphaAlternateRgb", &legacyAlternateRgb)) {
        if (legacyAlternateRgb < kNoImgdNonzeroAlphaRgb) imgdAlternateColors.push_back(legacyAlternateRgb);
        foundAny = true;
    }
    foundAny |= ExtractJsonUInt32(json, "gImgdNonzeroAlphaRgbTolerance", &imgdNonzeroAlphaRgbTolerance);
    foundAny |= ExtractJsonNumber(json, "gImgdMinTextureSize", &imgdMinTextureSize);
    foundAny |= ExtractJsonNumber(json, "gImgdDetectThrottleMs", &imgdDetectThrottleMs);
    foundAny |= ExtractJsonNumber(json, "gImgdNajiaFullTextureCrcEnabled", &imgdNajiaFullTextureCrcEnabled);
    foundAny |= ExtractJsonNumber(json, "gImgdNajiaPredictionMs", &imgdNajiaPredictionMs);
    foundAny |= ExtractJsonString(json, "gImgdCustomTextureResolutions", &imgdCustomTextureResolutions);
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
    gMOBASkillEdgeRotationStrength = std::isfinite(edgeRotationStrength)
        ? std::max(0.0, edgeRotationStrength) : kMOBASkillDefaultEdgeRotationStrength;
    gMOBASkillEdgeRotationReferenceLength = std::isfinite(edgeRotationReferenceLength)
        && edgeRotationReferenceLength > 0.0
        ? edgeRotationReferenceLength : kMOBASkillDefaultEdgeRotationReferenceLength;
    gMOBASkillEdgeNearNorthRotationDegrees = std::isfinite(edgeNearNorthRotationDegrees)
        ? ClampDouble(edgeNearNorthRotationDegrees, 0.0, 15.0) : kMOBASkillDefaultEdgeNearNorthRotationDegrees;
    gMOBASkillNorthXReachScale = std::isfinite(northXReachScale) && northXReachScale > 0.0
        ? northXReachScale : kMOBASkillDefaultNorthXReachScale;
    gMOBASkillNorthYReachScale = std::isfinite(northYReachScale) && northYReachScale > 0.0
        ? northYReachScale : kMOBASkillDefaultNorthYReachScale;
    gMOBASkillSouthXReachScale = std::isfinite(southXReachScale) && southXReachScale > 0.0
        ? southXReachScale : kMOBASkillDefaultSouthXReachScale;
    gMOBASkillSouthYReachScale = std::isfinite(southYReachScale) && southYReachScale > 0.0
        ? southYReachScale : kMOBASkillDefaultSouthYReachScale;
    gMOBASkillNorthDiagonalCorrectionDegrees = std::isfinite(northDiagonalCorrection)
        ? ClampDouble(northDiagonalCorrection, -15.0, 15.0) : kMOBASkillDefaultNorthDiagonalCorrectionDegrees;
    const MOBASkillNorthRotationRamp requestedNorthRamp = northRamp;
    const bool validNorthRamp = northRamp.startAngle >= 0.0
        && northRamp.startAngle < northRamp.endAngle && northRamp.endAngle <= 90.0;
    if (!validNorthRamp) {
        northRamp = MOBASkillNorthRotationRamp{};
    }
    gMOBASkillNorthRotationRamp = northRamp;
    gMOBASkillSouthCorrectionDegrees = std::isfinite(southCorrectionDegrees)
        ? ClampDouble(southCorrectionDegrees, 0.0, 15.0) : kMOBASkillDefaultSouthCorrectionDegrees;
    gMOBASkillLeftEdgeXPercent = ClampDouble(leftEdge, 0.0, 99.0);
    gMOBASkillRightEdgeXPercent = ClampDouble(rightEdge, gMOBASkillLeftEdgeXPercent + 1.0, 100.0);
    gDebugConsoleEnabled = debugConsoleEnabled != 0.0;
    gCustomCursorEnabled = customCursorEnabled != 0.0;
    gMOBASkillDebugOutputEnabled = mobaSkillDebugOutputEnabled != 0.0;
    gImgdMatchDebugOutputEnabled = imgdMatchDebugOutputEnabled != 0.0;
    gImgdColorSlotFallbackEnabled = imgdColorSlotFallbackEnabled != 0.0;
    gImgdColorMatchIgnoreAlpha = imgdColorMatchIgnoreAlpha != 0.0;
    gImgdNonzeroAlphaRgb.store(imgdNonzeroAlphaRgb, std::memory_order_relaxed);
    gImgdNonzeroAlphaAlternateColors.store(
        std::make_shared<const ImgdAlternateColors>(imgdAlternateColors), std::memory_order_relaxed);
    const int rgbTolerance = static_cast<int>(std::min(imgdNonzeroAlphaRgbTolerance, 255u));
    gImgdNonzeroAlphaRgbTolerance.store(rgbTolerance, std::memory_order_relaxed);
    gImgdMinTextureSize = static_cast<int>(ClampDouble(imgdMinTextureSize, 1.0, 64.0));
    gImgdDetectThrottleMs = static_cast<int>(
        ClampDouble(imgdDetectThrottleMs, 0.0, static_cast<double>(kImgdDetectThrottleMaxMs)));
    ApplyImgdDetectThrottleSetting();
    gImgdNajiaFullTextureCrcEnabled = imgdNajiaFullTextureCrcEnabled != 0.0;
    gImgdNajiaPredictionMs.store(std::isfinite(imgdNajiaPredictionMs)
        ? static_cast<int>(std::clamp(imgdNajiaPredictionMs, 0.0, 100.0)) : 25,
        std::memory_order_relaxed);
    SetImgdCustomTextureResolutions(imgdCustomTextureResolutions);
    ApplyImgdNajiaFullTextureCrcSetting();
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
    if (startup) {
        DebugPrint("=== Wrapper settings ===\n");
    }
    ReloadCustomCursors();

    DebugPrint("Wrapper north ramp: file=%s saved=(%.6g..%.6g) keysPresent=(%d,%d)"
        " applied=(%.6g..%.6g) invalidRange=%d\n",
        wrapperPath.c_str(), requestedNorthRamp.startAngle, requestedNorthRamp.endAngle,
        static_cast<int>(foundNorthStart), static_cast<int>(foundNorthEnd),
        northRamp.startAngle, northRamp.endAngle, static_cast<int>(!validNorthRamp));

    DebugPrint(
        "Wrapper settings loaded: debugConsole=%d MOBASkill strength=%.2f edgeWidth=%.2f northReachXY=(%.3f, %.3f) southReachXY=(%.3f, %.3f) anchors=(%.2f, %.2f) customCursor=%d mouse=%s moba=%s mobaRight=%s blank=%s\n",
        static_cast<int>(gDebugConsoleEnabled),
        gMOBASkillMaxAimXBiasPercent,
        gMOBASkillEdgeThresholdPercent,
        gMOBASkillNorthXReachScale,
        gMOBASkillNorthYReachScale,
        gMOBASkillSouthXReachScale,
        gMOBASkillSouthYReachScale,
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
    if (imgdNonzeroAlphaRgb < kNoImgdNonzeroAlphaRgb) {
        const char* alphaRange = gImgdColorMatchIgnoreAlpha ? "0..255" : "1..255";
        DebugPrint("IMGD color matching: RGB #%06X tolerance=%d per channel, alpha=%s\n",
            imgdNonzeroAlphaRgb, rgbTolerance, alphaRange);
        for (uint32_t alternateRgb : imgdAlternateColors) {
            DebugPrint("IMGD color matching: alternate RGB #%06X, exact, alpha=%s\n",
                alternateRgb, alphaRange);
        }
    }
    if (gImageMarkerProbeEnabled) {
        DebugPrint(
            "Image marker probe enabled: color=0x%08X log=%s\n",
            gImageMarkerProbeColor,
            GetImageMarkerProbeLogPath().c_str());
        AppendImageMarkerProbeLogLine("=== image marker probe settings loaded ===\n");
    }
    return true;
}

bool LoadWrapperSettings(const std::string& cfgPath, bool startup = false) {
    std::string wrapperPath = GetWrapperCfgPath();
    if (GetFileAttributesA(wrapperPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return LoadWrapperSettingsFromFile(wrapperPath, startup);
    }

    DebugPrint(
        "Wrapper settings: %s was not found; falling back to %s\n",
        wrapperPath.c_str(),
        cfgPath.c_str());
    return LoadWrapperSettingsFromFile(cfgPath, startup);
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

struct KmmLiveReloadStartup {
    HMODULE module = nullptr;
    FILETIME wrapperWriteTime = {};
    bool hasLoadedWrapperWriteTime = false;
};

DWORD WINAPI KmmLiveReloadThread(LPVOID param) {
    const auto startup = *static_cast<const KmmLiveReloadStartup*>(param);
    HMODULE hdPlayerModule = startup.module;
    std::vector<ReloadMarkerState> knownReloadMarkers = DiscoverReloadMarkers();
    const std::string wrapperPath = GetWrapperCfgPath();
    FILETIME knownWrapperWriteTime = startup.wrapperWriteTime;
    bool hasKnownWrapperWriteTime = startup.hasLoadedWrapperWriteTime;

    DebugPrint("=== Live reload ===\n");
    DebugPrint("KMM live reload thread started for %s\n", GetLiveUserFilesFolder().c_str());
    DebugPrint("KMM live reload: watching all *.cfg.reload markers\n\n");

    while (true) {
        FILETIME wrapperWriteTime = {};
        const bool hasWrapperFile = GetFileWriteTime(wrapperPath, &wrapperWriteTime);
        if (!hasWrapperFile) {
            hasKnownWrapperWriteTime = false;
        } else if (!hasKnownWrapperWriteTime || FileTimesDiffer(knownWrapperWriteTime, wrapperWriteTime)) {
            if (LoadWrapperSettingsFromFile(wrapperPath)) {
                knownWrapperWriteTime = wrapperWriteTime;
                hasKnownWrapperWriteTime = true;
            }
        }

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
            if (!hasWrapperFile) {
                LoadWrapperSettings(marker.cfgPath);
            }
            ReloadPackageCfg(hdPlayerModule, marker.cfgPath, marker.packageName);
            RestoreEditorSavedCfgs();
        }

        knownReloadMarkers = std::move(currentReloadMarkers);
        RestoreEditorSavedCfgs();
        Sleep(250);
    }
}

void LogHookError(const char* step, MH_STATUS status) {
    DebugPrint("BlueStacks dinput8 hook: %s failed with MinHook status %d\n", step, static_cast<int>(status));
}

DWORD WINAPI MainThread(LPVOID lpReserved) {
    AppendStartupLogLine("MainThread entered");
    SetImgdCustomTextureResolutions(kDefaultImgdCustomTextureResolutions);
    const std::string confPath = GetBlueStacksDataRoot() + "\\bluestacks.conf";
    const ImgdRamSetting ram = ReadImgdInstanceRam(confPath);
    gImgdAtlasSize = ram.ramMb >= 8192 ? 4096 : 2048;
    static KmmLiveReloadStartup liveReloadStartup;
    const bool hasStartupWriteTime = GetFileWriteTime(GetWrapperCfgPath(), &liveReloadStartup.wrapperWriteTime);
    const bool settingsLoaded = LoadWrapperSettings(GetBrawlStarsLiveCfgPath(), true);
    liveReloadStartup.hasLoadedWrapperWriteTime = settingsLoaded && hasStartupWriteTime;
    if (!settingsLoaded) {
        UpdateDebugConsoleVisibility();
        DebugPrint("=== Wrapper settings ===\n");
        DebugPrint("Using default wrapper settings\n");
        ReloadCustomCursors();
    }
    DebugPrint("\n=== Image detection ===\n");
    if (ram.ramMb) {
        DebugPrint("IMGD startup: RAM=%u MB from %s, atlas=%ux%u (config: %s)\n",
            ram.ramMb, ram.source.c_str(), gImgdAtlasSize, gImgdAtlasSize, confPath.c_str());
    } else {
        DebugPrint("IMGD startup: RAM unknown (%s), atlas=%ux%u (config: %s)\n",
            ram.source.c_str(), gImgdAtlasSize, gImgdAtlasSize, confPath.c_str());
    }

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
        ApplyImgdNajiaFullTextureCrcSetting();
        DebugPrint("\n=== Hooks ===\n");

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

        const auto inputBase = reinterpret_cast<uintptr_t>(hMod);
        auto inputMatches = [hMod, inputBase](uintptr_t rva, std::initializer_list<uint8_t> bytes) {
            return IsRvaInsideModule(hMod, rva + bytes.size() - 1)
                && std::memcmp(reinterpret_cast<const void*>(inputBase + rva), bytes.begin(), bytes.size()) == 0;
        };
        if (inputMatches(kImapBindingsHeldRva, {
            0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
            0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20,
            0x41, 0x56, 0x4C, 0x8B, 0x11, 0x48, 0x8B, 0x69, 0x08, 0x4C, 0x3B, 0xD5
        })) {
            status = MH_CreateHook(reinterpret_cast<void*>(inputBase + kImapBindingsHeldRva),
                &CustomImapBindingsHeld, reinterpret_cast<void**>(&pOriginalImapBindingsHeld));
            if (status != MH_OK) LogHookError("MH_CreateHook CustomImapBindingsHeld", status);
        }

        // ImapRtDpad, verified against HD-Player 5.22.286.1003.
        constexpr uintptr_t dpadVtableRva = 0x1C007A8;
        constexpr uintptr_t dpadDestroyRva = 0xD917F0;
        constexpr uintptr_t dpadKeyEventRva = 0xD92AD0;
        const auto* dpadVtable = reinterpret_cast<const uintptr_t*>(inputBase + dpadVtableRva);
        if (pOriginalImapBindingsHeld
            && IsRvaInsideModule(hMod, dpadVtableRva + 2 * sizeof(uintptr_t) - 1)
            && dpadVtable[0] == inputBase + dpadDestroyRva
            && dpadVtable[1] == inputBase + dpadKeyEventRva
            && inputMatches(dpadDestroyRva, {
                0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xDA,
                0x48, 0x8B, 0xF9, 0xE8, 0xCC, 0xC6, 0x6C, 0xFF, 0xF6, 0xC3, 0x01
            })
            && inputMatches(dpadKeyEventRva, {
                0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x44, 0x89, 0x40, 0x18,
                0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                0x48, 0x8D, 0x68, 0xA1, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00
            })) {
            auto* destroy = reinterpret_cast<void*>(inputBase + dpadDestroyRva);
            status = MH_CreateHook(destroy, &CustomDpadDestroy,
                reinterpret_cast<void**>(&pOriginalDpadDestroy));
            if (status != MH_OK) {
                LogHookError("MH_CreateHook CustomDpadDestroy", status);
            } else {
                status = MH_CreateHook(reinterpret_cast<void*>(inputBase + dpadKeyEventRva),
                    &CustomDpadKeyEvent, reinterpret_cast<void**>(&pOriginalDpadKeyEvent));
                if (status != MH_OK) {
                    LogHookError("MH_CreateHook CustomDpadKeyEvent", status);
                    MH_RemoveHook(destroy);
                } else {
                    DebugPrint("D-pad last-pressed priority hook created.\n");
                }
            }
        } else {
            DebugPrint("D-pad last-pressed priority unavailable for this HD-Player layout.\n");
        }

        constexpr uintptr_t dpadTickRva = 0xD93DE0;
        constexpr uintptr_t moveTouchRva = 0x456E90;
        constexpr uintptr_t flushTouchesRva = 0x457320;
        if (pOriginalDpadKeyEvent
            && IsRvaInsideModule(hMod, kInputMapperStatePtrRva + sizeof(void*) - 1)
            && IsRvaInsideModule(hMod, dpadVtableRva + 5 * sizeof(uintptr_t) - 1)
            && dpadVtable[4] == inputBase + dpadTickRva
            && inputMatches(dpadTickRva, {
                0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18,
                0x48, 0x89, 0x78, 0x20, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xA0, 0, 0, 0
            })
            && inputMatches(moveTouchRva, {0x40, 0x57, 0x48, 0x83, 0xEC, 0x10, 0x66, 0x48, 0x0F, 0x6E, 0xEA})
            && inputMatches(flushTouchesRva, {0x80, 0x3D, 0x89, 0xE0, 0xAD, 0x01, 0x00, 0x74, 0x45})) {
            pDpadMoveTouch = reinterpret_cast<MoveTouchFn>(inputBase + moveTouchRva);
            pDpadFlushTouches = reinterpret_cast<void (*)()>(inputBase + flushTouchesRva);
            gDpadMapperState = reinterpret_cast<const uint8_t* const*>(inputBase + kInputMapperStatePtrRva);
            auto* tick = reinterpret_cast<void*>(inputBase + dpadTickRva);
            status = MH_CreateHook(tick, &CustomDpadTick, reinterpret_cast<void**>(&pOriginalDpadTick));
            if (status != MH_OK) {
                LogHookError("MH_CreateHook CustomDpadTick", status);
            } else {
                DebugPrint("D-pad full-deflection hook created.\n");
            }
        } else {
            DebugPrint("D-pad full deflection unavailable for this HD-Player layout.\n");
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
                constexpr uint8_t skillTickSignature[] = {
                    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18,
                    0x48, 0x89, 0x78, 0x20, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xE0, 0, 0, 0,
                    0x0F, 0x29, 0x70, 0xE8, 0x0F, 0x29, 0x78, 0xD8
                };
                constexpr uintptr_t skillVtableRva = 0x1C00B60;
                constexpr uintptr_t touchPositionsRva = 0x1F35320;
                constexpr uintptr_t touchActiveRva = 0x1F353A0;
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
                        auto matches = [base](uintptr_t rva, std::initializer_list<uint8_t> signature) {
                            return std::memcmp(reinterpret_cast<const void*>(base + rva),
                                signature.begin(), signature.size()) == 0;
                        };
                        if (pOriginalMOBASkillTick
                            && IsRvaInsideModule(hMod, skillVtableRva + 4 * sizeof(void*) - 1)
                            && IsRvaInsideModule(hMod, touchActiveRva + 15)
                            && reinterpret_cast<void* const*>(base + skillVtableRva)[1] == keyEvent
                            && reinterpret_cast<uintptr_t const*>(base + skillVtableRva)[2] == base + 0xD9FFF0
                            && reinterpret_cast<uintptr_t const*>(base + skillVtableRva)[3] == base + 0xD9ECF0
                            && matches(0xD9FFF0, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x8B, 0x81, 0x30, 0x01, 0x00, 0x00})
                            && matches(0xD9ECF0, {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8D, 0xB9, 0x64, 0x01, 0x00, 0x00})
                            && matches(0x456E90, {0x40, 0x57, 0x48, 0x83, 0xEC, 0x10, 0x66, 0x48, 0x0F, 0x6E, 0xEA, 0x48, 0x8D, 0x3D, 0x5E, 0x91, 0xBA, 0xFF})
                            && matches(0x457320, {0x80, 0x3D, 0x89, 0xE0, 0xAD, 0x01, 0x00, 0x74, 0x45, 0xC6, 0x05, 0x80, 0xE0, 0xAD, 0x01, 0x00, 0x4C, 0x8D, 0x05, 0x69, 0xE0, 0xAD, 0x01, 0x33, 0xC0, 0x48, 0x8D, 0x0D, 0xE0, 0xDF, 0xAD, 0x01})
                            && matches(0x46F0B0, {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0x89, 0x08, 0x01, 0x00, 0x00})
                            && matches(0x46FE10, {0x48, 0x8B, 0x05, 0xF1, 0x54, 0xAC, 0x01, 0x48, 0x85, 0xC9, 0x74, 0x13, 0xC6, 0x40, 0x19})) {
                            pMoveTouch = reinterpret_cast<MoveTouchFn>(base + 0x456E90);
                            pFlushTouches = reinterpret_cast<void (*)()>(base + 0x457320);
                            pReleaseSkillTouch = reinterpret_cast<SkillTouchFn>(base + 0x46F0B0);
                            pSetActiveSkill = reinterpret_cast<SkillTouchFn>(base + 0x46FE10);
                            gImapTouchPositions = reinterpret_cast<uint8_t*>(base + touchPositionsRva);
                            gImapTouchActive = reinterpret_cast<const uint8_t*>(base + touchActiveRva);
                            status = MH_CreateHook(reinterpret_cast<void*>(base + 0xD9FFF0), &CustomMOBASkillMouseEvent,
                                reinterpret_cast<void**>(&pOriginalMOBASkillMouseEvent));
                            if (status != MH_OK) LogHookError("MH_CreateHook CustomMOBASkillMouseEvent", status);
                            status = MH_CreateHook(reinterpret_cast<void*>(base + 0xD9ECF0), &CustomMOBASkillGamepadEvent,
                                reinterpret_cast<void**>(&pOriginalMOBASkillGamepadEvent));
                            if (status != MH_OK) LogHookError("MH_CreateHook CustomMOBASkillGamepadEvent", status);
                            if (pOriginalMOBASkillMouseEvent && pOriginalMOBASkillGamepadEvent) {
                                gMOBASkillVtable = reinterpret_cast<const void*>(base + skillVtableRva);
                            }

                            const std::initializer_list<uint8_t> tapSignature{
                                0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
                                0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0xC0, 0, 0, 0
                            };
                            if (matches(0x472BA0, tapSignature)) {
                                status = MH_CreateHook(reinterpret_cast<void*>(base + 0x472BA0), &CustomTapKeyEvent,
                                    reinterpret_cast<void**>(&pOriginalTapKeyEvent));
                                if (status != MH_OK) LogHookError("MH_CreateHook CustomTapKeyEvent", status);
                            }
                            if (matches(0xD90910, tapSignature)) {
                                status = MH_CreateHook(reinterpret_cast<void*>(base + 0xD90910), &CustomTapRepeatKeyEvent,
                                    reinterpret_cast<void**>(&pOriginalTapRepeatKeyEvent));
                                if (status != MH_OK) LogHookError("MH_CreateHook CustomTapRepeatKeyEvent", status);
                            }
                        } else {
                            DebugPrint("MOBASkill Space cancel unavailable for this HD-Player layout.\n");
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
            "Emulator mouse input",
            {
                0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x8B, 0xEC,
                0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,
                0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4,
                0x48, 0x89, 0x45, 0xF0, 0x45, 0x8B, 0xF1, 0x49, 0x8B, 0xF0,
                0x8B, 0xDA, 0x48, 0x8B, 0xF9, 0x8D, 0x42, 0xFA, 0xA9, 0xF9, 0xFF, 0xFF, 0xFF
            },
            reinterpret_cast<void*>(&CustomBlueStacksMouseInput),
            reinterpret_cast<void**>(&pOriginalBlueStacksMouseInput));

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
        DebugPrint("\n");
        liveReloadStartup.module = hMod;
        if (HANDLE worker = CreateThread(nullptr, 0, KmmLiveReloadThread, &liveReloadStartup, 0, nullptr)) {
            CloseHandle(worker);
        } else {
            DebugPrint("=== Live reload ===\nKMM live reload thread failed to start (error %lu)\n\n",
                GetLastError());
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
