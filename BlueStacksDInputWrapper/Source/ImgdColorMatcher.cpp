#include "ImgdHooks.h"
#include "WrapperRuntime.h"

// ========================================================================
// 2. BLUESTACKS FIX (CUSTOM MATCHER)
// ========================================================================

MatcherFn pOriginalMatcher = nullptr;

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

    // mc is packed as 0xRRGGBBAA and compared against the first resolved
    // vertex color in each candidate triangle.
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
        const bool colorMatches = cPtr[0] == t0 && cPtr[1] == t1 && cPtr[2] == t2 &&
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
