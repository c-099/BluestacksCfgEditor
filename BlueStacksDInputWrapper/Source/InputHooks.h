#pragma once

#include "WrapperPlatform.h"

typedef void(*MOBASkillComputeAimCoordsFn)(void*, int, int, double*, double*, char);

inline constexpr uintptr_t kMOBASkillComputeAimCoordsRva = 0x47A470;

inline constexpr uintptr_t kMOBASkillKeyEventRva = 0xDAE0B0;

inline constexpr uintptr_t kMOBASkillTickRva = 0xDAF250;

inline constexpr uintptr_t kImapBindingsHeldRva = 0x465930;

inline constexpr uintptr_t kInputMapperStatePtrRva = 0x1F6BA68;

inline constexpr ULONGLONG kDefaultMOBASkillRechargeDelayMs = 80;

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

using MOBASkillDirectionalEventFn = int64_t (*)(void*, int, void*);

using TapKeyEventFn = void (*)(void*, unsigned int, unsigned int);

using TapRepeatKeyEventFn = char (*)(void*, unsigned int, unsigned int);

using MoveTouchFn = int64_t (*)(void*, uint64_t, char);

using SkillTouchFn = int64_t (*)(void*);
using StartMOBASkillTouchFn = int64_t (*)(void*, uintptr_t);

using DpadKeyEventFn = char (*)(void*, unsigned int, unsigned int);

using DpadDestroyFn = void* (*)(void*, unsigned char);

inline constexpr double kMOBASkillDefaultNorthXReachScale = 1.0;

inline constexpr double kMOBASkillDefaultNorthYReachScale = 1.0;

inline constexpr double kMOBASkillDefaultSouthXReachScale = 1.35;

inline constexpr double kMOBASkillDefaultSouthYReachScale = 1.5;

inline constexpr double kMOBASkillDefaultNorthDiagonalCorrectionDegrees = 1.2;

struct MOBASkillNorthRotationRamp {
    double startAngle = 10.0;
    double endAngle = 90.0;
};

inline constexpr double kMOBASkillDefaultSouthCorrectionDegrees = 7.0;

inline constexpr double kMOBASkillDefaultEdgeRotationStrength = 0.0;

inline constexpr double kMOBASkillDefaultEdgeRotationReferenceLength = 10.0;

inline constexpr double kMOBASkillDefaultEdgeNearNorthRotationDegrees = 3.5;

extern MOBASkillComputeAimCoordsFn pOriginalMOBASkillComputeAimCoords;

extern MOBASkillKeyEventFn pOriginalMOBASkillKeyEvent;
extern MOBASkillDirectionalEventFn pOriginalMOBASkillMouseEvent;
extern MOBASkillDirectionalEventFn pOriginalMOBASkillGamepadEvent;
extern TapKeyEventFn pOriginalTapKeyEvent;
extern TapRepeatKeyEventFn pOriginalTapRepeatKeyEvent;
extern MoveTouchFn pMoveTouch;
extern void (*pFlushTouches)();
extern SkillTouchFn pReleaseSkillTouch;
extern SkillTouchFn pSetActiveSkill;
extern StartMOBASkillTouchFn pOriginalStartMOBASkillTouch;
extern const uint8_t* const* gMOBASkillWindowStatePtr;
int64_t CustomStartMOBASkillTouch(void* runtime, uintptr_t context);
extern uint8_t* gImapTouchPositions;
extern const uint8_t* gImapTouchActive;
extern const void* gMOBASkillVtable;
extern void (*pOriginalMOBASkillTick)(void*);
extern ImapBindingsHeldFn pOriginalImapBindingsHeld;
extern const uint8_t* const* gInputMapperStatePtr;
extern std::atomic<ULONGLONG> gMOBASkillRechargeDelayMs;
extern DpadKeyEventFn pOriginalDpadKeyEvent;
extern DpadDestroyFn pOriginalDpadDestroy;
extern void (*pOriginalDpadTick)(void*);
extern MoveTouchFn pDpadMoveTouch;
extern void (*pDpadFlushTouches)();
extern const uint8_t* const* gDpadMapperState;
extern std::atomic<bool> gDpadFullDeflectionEnabled;
char CustomDpadKeyEvent(void* runtime, unsigned int eventType, unsigned int key);
void* CustomDpadDestroy(void* runtime, unsigned char flags);
void CustomDpadTick(void* runtime);
char CustomImapBindingsHeld(const ImapBindings* bindings);
extern double gMOBASkillNorthXReachScale;
extern double gMOBASkillNorthYReachScale;
extern double gMOBASkillSouthXReachScale;
extern double gMOBASkillSouthYReachScale;
extern double gMOBASkillNorthDiagonalCorrectionDegrees;
extern MOBASkillNorthRotationRamp gMOBASkillNorthRotationRamp;
extern double gMOBASkillSouthCorrectionDegrees;
extern double gMOBASkillEdgeThresholdPercent;
extern double gMOBASkillMaxAimXBiasPercent;
extern double gMOBASkillEdgeRotationStrength;
extern double gMOBASkillEdgeRotationReferenceLength;
extern double gMOBASkillEdgeNearNorthRotationDegrees;
extern double gMOBASkillLeftEdgeXPercent;
extern double gMOBASkillRightEdgeXPercent;
extern bool gMOBASkillDebugOutputEnabled;

void CustomMOBASkillComputeAimCoords(
    void* skillRuntime,
    int mouseX,
    int mouseY,
    double* outAimX,
    double* outAimY,
    char clampToDeadzone);
int64_t CustomMOBASkillMouseEvent(void* runtime, int eventType, void* eventData);
int64_t CustomMOBASkillGamepadEvent(void* runtime, int eventType, void* eventData);
void CustomTapKeyEvent(void* runtime, unsigned int eventType, unsigned int key);
char CustomTapRepeatKeyEvent(void* runtime, unsigned int eventType, unsigned int key);
void CustomMOBASkillTick(void* runtime);
int CustomMOBASkillKeyEvent(void* runtime, unsigned int eventType, unsigned int key);
