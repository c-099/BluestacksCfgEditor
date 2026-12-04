#include "ImgdHooks.h"
#include "WrapperRuntime.h"

ImgdGetVertexAttribStateFn pImgdGetVertexAttribState = nullptr;
constexpr size_t kNajiaScreenOriginOffset = 0x88;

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

std::atomic<int> gImgdNajiaPredictionMs{kDefaultImgdNajiaPredictionMs};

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
    if (predictionMs == 0) {
        track = {};
        return;
    }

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
    if (track.map != map || track.descriptor != descriptor ||
        elapsed > 350 ||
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
    constexpr double maxCorrection = 4.0;
    if (offset > maxCorrection) {
        offsetX *= maxCorrection / offset;
        offsetY *= maxCorrection / offset;
    }
    position[0] = std::clamp(x + offsetX, 0.0, 100.0);
    position[1] = std::clamp(y + offsetY, 0.0, 100.0);
}

// This hook decides whether to let the match through and, 
// for a local Najia color match, get/adjust its screen position.
int64_t __fastcall CustomStdUnorderedMapFindOrAdd(void* map, int64_t scratch, void* descriptor) {
    void* returnAddress = _ReturnAddress();


    if (gHdPlayerModuleBase && descriptor) {
        uintptr_t expectedReturnAddress =
            reinterpret_cast<uintptr_t>(gHdPlayerModuleBase) + kImgdMatchDescriptorCallSiteRva;
        if (reinterpret_cast<uintptr_t>(returnAddress) == expectedReturnAddress) {
            __try {
                const auto* image = static_cast<const uint8_t*>(descriptor);
                // HD-Player has accepted the triangle and written its screen position.
                if (image[0x40] &&
                    *reinterpret_cast<const uint32_t*>(image + 0x44) == kNajiaLocalMarkerRgba) {
                    UpdateNajiaScreenOrigin(map, descriptor, gImgdNajiaPredictionMs.load(std::memory_order_relaxed));
                }
                ImgdDescriptorMatchInfo info{};
                if (gImgdMatchDebugOutputEnabled && ReadImgdDescriptorMatchInfo(descriptor, &info)) {
                    const auto* rawPosition = image + kNajiaScreenOriginOffset;
                    const char* imageId = info.imageId[0] ? info.imageId : "<empty>";
                    double screen[2] = {};
                    char position[80] = "unavailable";
                    if (SafeCopyMemory(rawPosition, screen, sizeof(screen)) &&
                        std::isfinite(screen[0]) && std::isfinite(screen[1])) {
                        sprintf_s(position, "(%.6f,%.6f)", screen[0], screen[1]);
                    }
                    const auto tick = GetTickCount64();
                    if (info.detectColor) {
                        DebugPrint("IMGD imageId=%s matchColor=0x%08X screen=%s tickMs=%llu\n",
                            imageId, info.matchColor, position, tick);
                    } else {
                        DebugPrint("IMGD imageId=%s texture match screen=%s tickMs=%llu\n",
                            imageId, position, tick);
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
