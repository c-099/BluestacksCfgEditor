#include "ImgdHooks.h"
#include "WrapperRuntime.h"

// ========================================================================
// 2. BLUESTACKS FIX (CUSTOM MATCHER)
// ========================================================================

MatcherFn pOriginalMatcher = nullptr;

// The triangle scan of HD-Player's Imgd color marker matcher preserves the
// stream positions and cursor behavior expected by the caller.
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

    const bool probe = gImageMarkerProbeEnabled && mc == gImageMarkerProbeColor;
    if (probe) {
        LogImageMarkerProbeCall(callerReturnAddress, scanState, mode, p4, mc, idxData, idxType, stride);
        LogImageMarkerProbeScan(callerReturnAddress, scanState, mode, p4, mc, idxData, idxType, stride);
    }

    // RGBA bytes are little-endian in memory, while mc is 0xRRGGBBAA.
    const uint32_t target = _byteswap_ulong(mc);
    const uint32_t step = mode == 5 ? 1 : 3;
    auto scan = [&](auto vertexAt) -> uint8_t {
        for (uint32_t endIdx = cursor; endIdx + 2 < maxVerts; endIdx += step) {
            const uint32_t v0 = vertexAt(endIdx);
            const uint32_t v1 = vertexAt(endIdx + 1);
            const uint32_t v2 = vertexAt(endIdx + 2);

            // This filter is part of the working patch behavior. The original
            // Ghidra function did not show this check, but removing it broke the
            // practical fix by allowing degenerate triangles to match.
            if (v0 == v1 || v1 == v2 || v0 == v2) {
                continue;
            }

            // Test the first vertex before reading any other colors. outIdx returns the
            // stream positions, not the resolved vertex ids, because the caller
            // expects texture-coordinate/index positions.
            uint8_t* cPtr = colorBuf + (v0 * stride);
            uint32_t rgba;
            memcpy(&rgba, cPtr, sizeof(rgba)); // The color stream may be unaligned.
            if (rgba == target) {
                // A mixed triangle is not a confirmed local Najia projectile.
                if (mc == kNajiaLocalMarkerRgba &&
                    (memcmp(colorBuf + (v1 * stride), cPtr, sizeof(rgba)) != 0 ||
                     memcmp(colorBuf + (v2 * stride), cPtr, sizeof(rgba)) != 0)) continue;
                if (probe) {
                    LogImageMarkerProbeMatch(callerReturnAddress, scanState, mode, p4, mc,
                        idxData, idxType, stride, endIdx, v0, v1, v2, cPtr);
                }
                outIdx[0] = endIdx; outIdx[1] = endIdx + 1; outIdx[2] = endIdx + 2;
                // Advance past the matched triplet so repeated calls do not return
                // the same marker forever.
                scanState->cursor = endIdx + 3;
                return 1;
            }
        }
        return 0;
    };

    if (idxData) {
        switch (idxType) {
        case 0x1401: return scan([&](uint32_t i) { return static_cast<const uint8_t*>(idxData)[i]; });
        case 0x1403: return scan([&](uint32_t i) { return static_cast<const uint16_t*>(idxData)[i]; });
        case 0x1405: return scan([&](uint32_t i) { return static_cast<const uint32_t*>(idxData)[i]; });
        }
    }
    return scan([](uint32_t i) { return i; });
}

// Replacement for HD-Player's Imgd color marker matcher.
uint8_t CustomMatcherImpl(ImgdState* state, int mode, short* outIdx, int p4, uint32_t mc, void* callerReturnAddress) {
    // flag/mode guards here changed behavior in a way that broke detection.
    if (!state || !outIdx) return 0;

    if (mc != kNajiaLocalMarkerRgba) {
        return ScanImgdMarkerColorStream(state, mode, p4, outIdx, mc, callerReturnAddress);
    }
    if (!pImgdGetVertexAttribState || !state->idxStruct) return 0;

    void* detectCtx =
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(state->idxStruct) - 8);
    if (!IsReadableRange(detectCtx, 0x58)) return 0;

    auto* slot2 = static_cast<ImgdState*>(pImgdGetVertexAttribState(detectCtx, 2));
    if (!slot2 || slot2 == state || !IsReadableRange(slot2, sizeof(*slot2))) return 0;
    if (slot2->attribDisabled || !slot2->colorBuf ||
        slot2->compCount != 4 || slot2->type != 0x1401 ||
        slot2->maxVerts != state->maxVerts || slot2->stride < 4 || slot2->stride > 256 ||
        !IsReadableRange(slot2->colorBuf, 4)) return 0;

    return ScanImgdMarkerColorStream(slot2, mode, p4, outIdx, mc, callerReturnAddress);
}

uint8_t CustomMatcher(ImgdState* state, int mode, short* outIdx, int p4, uint32_t mc) {
    __try {
        return CustomMatcherImpl(state, mode, outIdx, p4, mc, _ReturnAddress());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("Imgd_FindColorMarkerTriangle", "The hook hit an exception while reading the updated runtime layout.");
        return 0;
    }
}
