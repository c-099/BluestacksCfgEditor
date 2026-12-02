#include "ImgdHooks.h"
#include "WrapperRuntime.h"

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
//   IMGD slot3  - the triangle's vertex colors plus a histogram of the most
//                 frequent colors in the slot-3 stream of the draw call
//   IMGD alt    - other 4-component unsigned-byte color streams near the
//                 detect context, in case the tint lives in another slot
//
// BlueStacks 5.22.291.1008 (HD-Player.exe, image base 0x140000000).
// imgdImageDetect calls imgdDetectFromVertexData at RVA 0x40D8FF.
//
// imgdBuildVertexAttribState stores (detectCtx + 8) in ImgdState.idxStruct, so
// the detect context of the running imgdImageDetect call can be recovered from
// the captured texture-coordinate state as idxStruct - 8. No GL calls are made
// anywhere in this path; everything is read from the engine's own cached
// attribute states.

constexpr uintptr_t kImgdDetectFromVertexDataCallSiteRva = 0x40D904;
constexpr uint32_t kImgdColorScanMaxVertices = 65536;
constexpr size_t kImgdColorHistogramEntries = 48;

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
    int componentCount = std::min(attr.compCount, 4);
    const size_t colorBytes = static_cast<size_t>(componentCount * componentSize);
    if (colorBytes > static_cast<size_t>(stride)) return false;
    uint8_t rgba[4] = { 0, 0, 0, 0xFF };
    uint8_t raw[4 * sizeof(float)] = {};
    if (!SafeCopyMemory(element, raw, colorBytes)) return false;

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

struct NajiaMatchSample {
    ULONGLONG timeMs;
    double rawPosition[2];
};

constexpr size_t kNajiaScreenOriginOffset = 0x88;

void LogImgdTriangleColors(
    const char* imageId, int slot, const ImgdState& state,
    const NajiaMatchSample* sample = nullptr) {
    uint8_t colors[3][4] = {};
    for (int i = 0; i < 3; ++i) {
        uint32_t vertex = 0;
        if (!ResolveImgdAttribVertex(
                state,
                static_cast<uint16_t>(tImgdMatchTriIndices[i]),
                tImgdMatchBaseVertex,
                &vertex) ||
            !ReadImgdVertexColorBytes(state, vertex, colors[i])) {
            if (slot == 2) {
                if (sample) {
                    DebugPrint("IMGD imageId=%s slot2 triangle colors=unavailable tickMs=%llu raw=(%.6f,%.6f)\n",
                        imageId, sample->timeMs, sample->rawPosition[0], sample->rawPosition[1]);
                } else {
                    DebugPrint("IMGD imageId=%s slot2 triangle colors=unavailable\n", imageId);
                }
            }
            return;
        }
    }

    if (sample) {
        DebugPrint(
            "IMGD imageId=%s slot%d triangle colors=(0x%08X,0x%08X,0x%08X) tickMs=%llu raw=(%.6f,%.6f)\n",
            imageId, slot, PackImgdColor(colors[0]), PackImgdColor(colors[1]), PackImgdColor(colors[2]),
            sample->timeMs, sample->rawPosition[0], sample->rawPosition[1]);
        return;
    }

    DebugPrint(
        "IMGD imageId=%s slot%d triangle colors=(0x%08X,0x%08X,0x%08X)\n",
        imageId,
        slot,
        PackImgdColor(colors[0]),
        PackImgdColor(colors[1]),
        PackImgdColor(colors[2]));
}

void LogImgdMatchVertexColors(const char* imageId, const NajiaMatchSample* najiaSample) {
    if (!tImgdMatchUvState) return;
    if (GetTickCount() - tImgdMatchTriTick > 500) return;

    ImgdState uvState = {};
    if (!SafeReadValue(tImgdMatchUvState, &uvState)) return;
    if (!uvState.idxStruct) return;

    uintptr_t detectCtx = reinterpret_cast<uintptr_t>(uvState.idxStruct) - 8;
    if (!IsReadableRange(reinterpret_cast<const void*>(detectCtx), 0x58)) return;

    if (!pImgdGetVertexAttribState) return;

    void* slot3State = pImgdGetVertexAttribState(reinterpret_cast<void*>(detectCtx), 3);
    if (slot3State) {
        ImgdState colorState = {};
        if (SafeReadValue(slot3State, &colorState) && !colorState.attribDisabled &&
            colorState.colorBuf) {
            LogImgdTriangleColors(imageId, 3, colorState);

            ImgdColorCount topColors[6] = {};
            uint32_t distinct = 0;
            uint32_t scanned = 0;
            ScanImgdColorHistogram(colorState, topColors, 6, &distinct, &scanned);
            if (scanned > 0) {
                DebugPrint(
                    "IMGD imageId=%s slot3 colors scanned=%u distinct=%u top:",
                    imageId,
                    scanned,
                    distinct);
                for (int i = 0; i < 6 && topColors[i].count > 0; ++i) {
                    DebugPrint(" 0x%08X x%u", topColors[i].color, topColors[i].count);
                }
                DebugPrint("\n");
            }
        }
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
            "IMGD imageId=%s alternate color stream %d scanned=%u distinct=%u top:",
            imageId,
            i + 1,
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
        if (slot == 2 && strcmp(imageId, "Najia") == 0) {
            LogImgdTriangleColors(imageId, slot, slotState, najiaSample);
        }
        if (slotState.type != 0x1401 || slotState.compCount < 3) continue;

        ImgdColorCount topColors[4] = {};
        uint32_t distinct = 0;
        uint32_t scanned = 0;
        ScanImgdColorHistogram(slotState, topColors, 4, &distinct, &scanned);
        if (scanned == 0) continue;

        DebugPrint(
            "IMGD imageId=%s slot%d colors scanned=%u distinct=%u top:",
            imageId,
            slot,
            scanned,
            distinct);
        for (int j = 0; j < 4 && topColors[j].count > 0; ++j) {
            DebugPrint(" 0x%08X x%u", topColors[j].color, topColors[j].count);
        }
        DebugPrint("\n");
    }
}

// ImageDetectDescriptor layout: imageId std::string at +0x00, DetectColor at
// +0x40, and MatchColor at +0x44.
struct ImgdDescriptorMatchInfo {
    char imageId[160];
    uint8_t detectColor;
    uint32_t matchColor;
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
    return true;
}

StdUnorderedMapFindOrAddFn pOriginalStdUnorderedMapFindOrAdd = nullptr;

std::atomic<int> gImgdNajiaPredictionMs{200};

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
    auto* position = reinterpret_cast<double*>(static_cast<uint8_t*>(descriptor) + kNajiaScreenOriginOffset);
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
}

int64_t __fastcall CustomStdUnorderedMapFindOrAdd(void* map, int64_t scratch, void* descriptor) {
    void* returnAddress = _ReturnAddress();
    const int najiaPredictionMs = gImgdNajiaPredictionMs.load(std::memory_order_relaxed);

    if ((gImgdMatchDebugOutputEnabled || najiaPredictionMs > 0) &&
        gHdPlayerModuleBase && descriptor) {
        uintptr_t expectedReturnAddress =
            reinterpret_cast<uintptr_t>(gHdPlayerModuleBase) + kImgdMatchDescriptorCallSiteRva;
        if (reinterpret_cast<uintptr_t>(returnAddress) == expectedReturnAddress) {
            __try {
                ImgdDescriptorMatchInfo info = {};
                if (ReadImgdDescriptorMatchInfo(descriptor, &info)) {
                    const bool isNajia = !info.detectColor && strcmp(info.imageId, "Najia") == 0;
                    NajiaMatchSample najiaSample = {};
                    bool haveNajiaSample = false;
                    if (gImgdMatchDebugOutputEnabled && isNajia) {
                        najiaSample.timeMs = GetTickCount64();
                        haveNajiaSample = SafeCopyMemory(
                            static_cast<const uint8_t*>(descriptor) + kNajiaScreenOriginOffset,
                            najiaSample.rawPosition, sizeof(najiaSample.rawPosition));
                    }
                    if (najiaPredictionMs > 0 && isNajia) {
                        UpdateNajiaScreenOrigin(map, descriptor, najiaPredictionMs);
                    }
                    if (gImgdMatchDebugOutputEnabled) {
                        const char* imageId = info.imageId[0] ? info.imageId : "<empty>";
                        if (info.detectColor) {
                            DebugPrint("IMGD imageId=%s matchColor=0x%08X\n", imageId, info.matchColor);
                        } else {
                            LogImgdMatchVertexColors(imageId, haveNajiaSample ? &najiaSample : nullptr);
                        }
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
