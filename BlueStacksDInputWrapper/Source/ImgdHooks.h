#pragma once

#include "WrapperPlatform.h"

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

typedef void*(__fastcall* ImgdGetVertexAttribStateFn)(void* detectCtx, int index);

inline constexpr uintptr_t kImgdMatchDescriptorCallSiteRva = 0x40DB5D;

inline constexpr char kDefaultImgdCustomTextureResolutions[] = "430x766";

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

typedef char(__fastcall* ImgdDetectFromVertexDataFn)(
    void* state,
    int64_t unused,
    int drawMode,
    float* textureCoord,
    int16_t* outIndices,
    unsigned int count,
    int* outCount,
    int baseVertex);

typedef int64_t(__fastcall* StdUnorderedMapFindOrAddFn)(
    void* map,
    int64_t scratch,
    void* descriptor);

inline constexpr int kImgdDetectThrottleMaxMs = 10000;

struct ImgdRamSetting {
    unsigned int ramMb = 0;
    std::string source;
};

extern MatcherFn pOriginalMatcher;

uint8_t CustomMatcher(ImgdState* state, int mode, short* outIdx, int p4, uint32_t mc);

extern bool gImgdMatchDebugOutputEnabled;
extern int gImgdMinTextureSize;
extern int gImgdDetectThrottleMs;
extern bool gImgdNajiaFullTextureCrcEnabled;

extern bool gImageMarkerProbeEnabled;
extern uint32_t gImageMarkerProbeColor;

extern std::string gImageMarkerProbeLogPath;

extern LONG gImageMarkerProbeCallLogCount;
extern LONG gImageMarkerProbeMatchLogCount;
extern DWORD gImageMarkerProbeLastCallLogTick;

std::string GetImageMarkerProbeLogPath();
void AppendImageMarkerProbeLogLine(const char* line);
void LogImageMarkerProbeCall(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride);

int EffectiveImgdMinTextureSize();
extern unsigned int gImgdAtlasSize;
extern ImgdOnTexImage2DFn pOriginalImgdOnTexImage2D;
extern ImgdOnTexSubImage2DFn pOriginalImgdOnTexSubImage2D;
extern ImgdOnCompressedTexImage2DFn pOriginalImgdOnCompressedTexImage2D;
extern ImgdOnCompressedTexSubImage2DFn pOriginalImgdOnCompressedTexSubImage2D;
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
    int64_t pixels);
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
    int64_t pixels);
void __fastcall CustomImgdOnCompressedTexImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    int width,
    int height,
    int border,
    int imageSize,
    char* data);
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
    char* data);
extern ImgdDetectFromVertexDataFn pOriginalImgdDetectFromVertexData;
extern ImgdGetVertexAttribStateFn pImgdGetVertexAttribState;
extern bool gImgdColorSlotFallbackEnabled;
extern bool gImgdColorMatchIgnoreAlpha;
char __fastcall CustomImgdDetectFromVertexData(
    void* state,
    int64_t unused,
    int drawMode,
    float* textureCoord,
    int16_t* outIndices,
    unsigned int count,
    int* outCount,
    int baseVertex);
extern StdUnorderedMapFindOrAddFn pOriginalStdUnorderedMapFindOrAdd;
extern std::atomic<int> gImgdNajiaPredictionMs;
int64_t __fastcall CustomStdUnorderedMapFindOrAdd(void* map, int64_t scratch, void* descriptor);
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

void ApplyImgdDetectThrottleSetting();
void SetImgdCustomTextureResolutions(std::string_view setting);
ImgdRamSetting ReadImgdInstanceRam(const std::string& confPath);
void ApplyImgdNajiaFullTextureCrcSetting();
