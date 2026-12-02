#include "Configuration.h"
#include "ImgdHooks.h"
#include "InputHooks.h"
#include "WrapperRuntime.h"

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

bool LoadWrapperSettingsFromFile(const std::string& wrapperPath, bool startup) {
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
    double imgdMinTextureSize = static_cast<double>(gImgdMinTextureSize);
    double imgdDetectThrottleMs = static_cast<double>(gImgdDetectThrottleMs);
    double imgdNajiaFullTextureCrcEnabled = 1.0;
    double imgdNajiaPredictionMs = 200.0;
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
    gImgdMinTextureSize = static_cast<int>(ClampDouble(imgdMinTextureSize, 1.0, 64.0));
    gImgdDetectThrottleMs = static_cast<int>(
        ClampDouble(imgdDetectThrottleMs, 0.0, static_cast<double>(kImgdDetectThrottleMaxMs)));
    ApplyImgdDetectThrottleSetting();
    gImgdNajiaFullTextureCrcEnabled = imgdNajiaFullTextureCrcEnabled != 0.0;
    gImgdNajiaPredictionMs.store(std::isfinite(imgdNajiaPredictionMs)
        ? static_cast<int>(std::clamp(imgdNajiaPredictionMs, 0.0, 200.0)) : 200,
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
    if (gImageMarkerProbeEnabled) {
        DebugPrint(
            "Image marker probe enabled: color=0x%08X log=%s\n",
            gImageMarkerProbeColor,
            GetImageMarkerProbeLogPath().c_str());
        AppendImageMarkerProbeLogLine("=== image marker probe settings loaded ===\n");
    }
    return true;
}

bool LoadWrapperSettings(const std::string& cfgPath, bool startup) {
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
