#include "InputHooks.h"
#include "WrapperRuntime.h"

MOBASkillComputeAimCoordsFn pOriginalMOBASkillComputeAimCoords = nullptr;

// ========================================================================
// 3. BRAWL STARS MOBASKILL AIM COMPENSATION
// ========================================================================
// BlueStacks 5.22.291.1008 (HD-Player.exe, image base 0x140000000).

constexpr unsigned int kImapSpace = 20;
constexpr unsigned int kImapShift = 6;
constexpr unsigned int kImapRightButton = 132;
constexpr unsigned int kImapKeyDown = 1;
constexpr unsigned int kImapKeyUp = 2;

constexpr ULONGLONG kMOBASkillCancelDelayMs = 100;
constexpr auto kMOBASkillCancelCenterHold = std::chrono::milliseconds(120);
constexpr int kMOBASkillCancelReturnSteps = 4;
constexpr float kMOBASkillCenteredCancelNudgePercent = 8.0f;

MOBASkillKeyEventFn pOriginalMOBASkillKeyEvent = nullptr;

MOBASkillDirectionalEventFn pOriginalMOBASkillMouseEvent = nullptr;
MOBASkillDirectionalEventFn pOriginalMOBASkillGamepadEvent = nullptr;

TapKeyEventFn pOriginalTapKeyEvent = nullptr;
TapRepeatKeyEventFn pOriginalTapRepeatKeyEvent = nullptr;

MoveTouchFn pMoveTouch = nullptr;
void (*pFlushTouches)() = nullptr;
SkillTouchFn pReleaseSkillTouch = nullptr;
SkillTouchFn pSetActiveSkill = nullptr;
StartMOBASkillTouchFn pOriginalStartMOBASkillTouch = nullptr;
const uint8_t* const* gMOBASkillWindowStatePtr = nullptr;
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

constexpr double kMOBASkillScreenPercentMax = 100.0;
// Lateral aim bias is calibrated at this aim-vector length (screen percent).
// Shorter and longer aim vectors scale the bias so the angular correction stays
// roughly constant instead of shrinking as the aim line grows.

double gMOBASkillNorthXReachScale = kMOBASkillDefaultNorthXReachScale;

double gMOBASkillNorthYReachScale = kMOBASkillDefaultNorthYReachScale;

double gMOBASkillSouthXReachScale = kMOBASkillDefaultSouthXReachScale;

double gMOBASkillSouthYReachScale = kMOBASkillDefaultSouthYReachScale;

double gMOBASkillNorthDiagonalCorrectionDegrees = kMOBASkillDefaultNorthDiagonalCorrectionDegrees;

MOBASkillNorthRotationRamp gMOBASkillNorthRotationRamp;

double gMOBASkillSouthCorrectionDegrees = kMOBASkillDefaultSouthCorrectionDegrees;

double gMOBASkillEdgeThresholdPercent = 35.0;
double gMOBASkillMaxAimXBiasPercent = 1.2;

double gMOBASkillEdgeRotationStrength = kMOBASkillDefaultEdgeRotationStrength;

double gMOBASkillEdgeRotationReferenceLength = kMOBASkillDefaultEdgeRotationReferenceLength;

double gMOBASkillEdgeNearNorthRotationDegrees = kMOBASkillDefaultEdgeNearNorthRotationDegrees;
DWORD gMOBASkillLastDebugPrintTick = 0;
double gMOBASkillLeftEdgeXPercent = 11.8;
double gMOBASkillRightEdgeXPercent = 88.2;
bool gMOBASkillDebugOutputEnabled = false;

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

static void MoveCursorToMOBASkillOrigin(const void* runtime) {
    const auto* skill = static_cast<const uint8_t*>(runtime);
    const auto* config = *reinterpret_cast<const uint8_t* const*>(skill + 0xF8);
    if (!config) return;

    // Reuse the native per-control string so the marker survives BlueStacks cfg load/save.
    constexpr char marker[] = "CursorToOrigin";
    const auto* selectedSkillType = config + 0x1D0;
    const auto length = *reinterpret_cast<const size_t*>(selectedSkillType + 0x10);
    const auto capacity = *reinterpret_cast<const size_t*>(selectedSkillType + 0x18);
    if (length != sizeof(marker) - 1) return;
    const auto* value = capacity < 16
        ? reinterpret_cast<const char*>(selectedSkillType)
        : *reinterpret_cast<const char* const*>(selectedSkillType);
    if (!value || std::memcmp(value, marker, sizeof(marker) - 1) != 0) return;

    // These are the resolved OriginXExpr/OriginYExpr values used by native aim math.
    const double xPercent = *reinterpret_cast<const double*>(skill + 0xD8);
    const double yPercent = *reinterpret_cast<const double*>(skill + 0xE0);
    if (!std::isfinite(xPercent) || xPercent < 0.0 || xPercent > 100.0
        || !std::isfinite(yPercent) || yPercent < 0.0 || yPercent > 100.0) return;

    const auto* windowState = *gMOBASkillWindowStatePtr;
    const auto* mapper = *gInputMapperStatePtr;
    if (!windowState || !mapper) return;
    const HWND window = *reinterpret_cast<const HWND*>(windowState + 0x110);
    const HWND foreground = GetForegroundWindow();
    if (!window || !foreground || GetAncestor(window, GA_ROOT) != foreground) return;

    const int mapperWidth = *reinterpret_cast<const int*>(mapper + 0x08);
    const int mapperHeight = *reinterpret_cast<const int*>(mapper + 0x0C);
    RECT client{};
    if (mapperWidth <= 0 || mapperHeight <= 0 || !GetClientRect(window, &client)
        || client.right <= 0 || client.bottom <= 0) return;

    POINT position{
        std::min(client.right - 1, std::lround(client.right * xPercent / 100.0)),
        std::min(client.bottom - 1, std::lround(client.bottom * yPercent / 100.0)),
    };
    if (!ClientToScreen(window, &position) || !SetCursorPos(position.x, position.y)) return;

    // SetCursorPos queues mouse movement. The native touch start reads these
    // coordinates synchronously, before the queued event can reach the mapper.
    auto* mousePixels = const_cast<int*>(reinterpret_cast<const int*>(mapper + 0x50));
    mousePixels[0] = std::min(mapperWidth - 1, static_cast<int>(std::lround(mapperWidth * xPercent / 100.0)));
    mousePixels[1] = std::min(mapperHeight - 1, static_cast<int>(std::lround(mapperHeight * yPercent / 100.0)));
}

int64_t CustomStartMOBASkillTouch(void* runtime, uintptr_t context) {
    __try {
        MoveCursorToMOBASkillOrigin(runtime);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        DebugPrint("MOBASkill cursor move: could not read the skill or viewport state.\n");
    }
    return pOriginalStartMOBASkillTouch(runtime, context);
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
