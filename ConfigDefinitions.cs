using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Encodings.Web;

namespace BrawlStacksEditor;

internal enum FieldKind
{
    String,
    Int,
    Float,
    Bool,
    StringList,
}

internal sealed record FieldDefinition(string Name, FieldKind Kind);

internal sealed record WrapperSettingDefinition(string Name, double DefaultValue);

internal sealed record WrapperStringSettingDefinition(string Name, string DefaultValue);

internal static class ConfigDefinitions
{
    internal const string DefaultPackage = "com.supercell.brawlstars";
    internal const string LegacyWrapperConfigKey = "DInputWrapper";
    internal const string WrapperConfigFileName = "dinput8-config.json";

    internal static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
    };

    internal static readonly IReadOnlyList<FieldDefinition> CommonFields =
    [
        new("X", FieldKind.Float),
        new("Y", FieldKind.Float),
        new("ShowOnOverlay", FieldKind.Bool),
        new("StartCondition", FieldKind.String),
        new("EnableCondition", FieldKind.String),
        new("XExpr", FieldKind.String),
        new("YExpr", FieldKind.String),
        new("XOverlayOffset", FieldKind.String),
        new("YOverlayOffset", FieldKind.String),
        new("GuidanceCategory", FieldKind.String),
    ];

    internal static readonly IReadOnlyDictionary<string, IReadOnlyList<FieldDefinition>> TypeFields =
        new Dictionary<string, IReadOnlyList<FieldDefinition>>(StringComparer.Ordinal)
        {
            ["Dpad"] =
            [
                new("KeyUp", FieldKind.String),
                new("KeyDown", FieldKind.String),
                new("KeyLeft", FieldKind.String),
                new("KeyRight", FieldKind.String),
                new("GamepadStick", FieldKind.String),
                new("XRadius", FieldKind.Float),
                new("DeadzoneRadius", FieldKind.Float),
                new("Speed", FieldKind.Float),
                new("ActivationSpeed", FieldKind.Float),
                new("ActivationTime", FieldKind.Int),
            ],
            ["MOBASkill"] =
            [
                new("KeyActivate", FieldKind.String),
                new("KeyActivate_alt1", FieldKind.String),
                new("KeyCancel", FieldKind.String),
                new("KeyAutocastToggle", FieldKind.String),
                new("OriginX", FieldKind.Float),
                new("OriginY", FieldKind.Float),
                new("CancelX", FieldKind.Float),
                new("CancelY", FieldKind.Float),
                new("YAxisRatio", FieldKind.Float),
                new("XRadius", FieldKind.Float),
                new("DeadZoneRadius", FieldKind.Float),
                new("Speed", FieldKind.Float),
                new("CancelSpeed", FieldKind.Float),
                new("MinSwipeRadius", FieldKind.Float),
                new("NoCancelTime", FieldKind.Int),
                new("MinSkillTime", FieldKind.Int),
                new("MinSkillHoldTime", FieldKind.Int),
                new("IsCancelSkillEnabled", FieldKind.Bool),
                new("AutoAttack", FieldKind.Bool),
                new("StopMOBADpad", FieldKind.Bool),
                new("AutocastEnabled", FieldKind.Bool),
                new("AdvancedMode", FieldKind.Bool),
                new("OriginXExpr", FieldKind.String),
                new("OriginYExpr", FieldKind.String),
                new("CancelXExpr", FieldKind.String),
                new("CancelYExpr", FieldKind.String),
                new("CancelXOverlayOffset", FieldKind.String),
                new("CancelYOverlayOffset", FieldKind.String),
                new("CancelShowOnOverlayExpr", FieldKind.String),
                new("SelectedSkillType", FieldKind.String),
            ],
            ["Tap"] =
            [
                new("Key", FieldKind.String),
            ],
            ["TapRepeat"] =
            [
                new("Key", FieldKind.String),
                new("Count", FieldKind.Int),
                new("Delay", FieldKind.Int),
                new("RepeatUntilKeyUp", FieldKind.Bool),
            ],
            ["Script"] =
            [
                new("Key", FieldKind.String),
                new("Commands", FieldKind.StringList),
            ],
        };

    internal static readonly IReadOnlyList<WrapperSettingDefinition> WrapperSettings =
    [
        new("gDebugConsoleEnabled", 0.0),
        new("gSuppressEmulatorMouseWheel", 1.0),
        new("gMOBASkillRechargeDelayMs", 80.0),
        new("gMOBASkillEdgeThresholdPercent", 35.0),
        new("gMOBASkillMaxAimXBiasPercent", 1.2),
        new("gMOBASkillEdgeRotationStrength", 0.0),
        new("gMOBASkillEdgeRotationReferenceLength", 10.0),
        new("gMOBASkillEdgeNearNorthRotationDegrees", 3.5),
        new("gMOBASkillNorthXReachScale", 1.0),
        new("gMOBASkillNorthYReachScale", 1.0),
        new("gMOBASkillSouthXReachScale", 1.35),
        new("gMOBASkillSouthYReachScale", 1.5),
        new("gMOBASkillNorthDiagonalCorrectionDegrees", 1.2),
        new("gMOBASkillNorthRampStartAngle", 10.0),
        new("gMOBASkillNorthRampEndAngle", 90.0),
        new("gMOBASkillSouthCorrectionDegrees", 7.0),
        new("gMOBASkillLeftEdgeXPercent", 11.8),
        new("gMOBASkillRightEdgeXPercent", 88.2),
        new("gCustomCursorEnabled", 1.0),
        new("gMOBASkillDebugOutputEnabled", 0.0),
        new("gImgdMatchDebugOutputEnabled", 0.0),
        new("gDpadFullDeflectionEnabled", 1.0),
        new("gImgdDetectThrottleMs", 25.0),
        new("gImgdNajiaPredictionMs", 80.0),
    ];

    internal static readonly IReadOnlyList<string> ObsoleteWrapperSettings =
    [
        "gImgdMatchMapHookEnabled",
        "gImgdNajiaFullTextureCrcEnabled",
        "gImgdNajiaColorPredictionMs",
        "gImgdNajiaTrackingEnabled",
        "gImgdColorMatchIgnoreAlpha",
        "gImgdColorSlotFallbackEnabled",
        "gImgdMinTextureSize",
        "gImgdNonzeroAlphaRgb",
        "gImgdNonzeroAlphaAlternateRgb",
        "gImgdNonzeroAlphaRgbTolerance",
        "gMOBASkillAimBiasReferenceLengthPercent",
        "gMOBASkillNorthRampMidAngle",
        "gMOBASkillNorthRampPeakAngle",
        "gMOBASkillNorthPeakWeight",
        "gMOBASkillSouthReachScale",
        "gMOBASkillNorthYReachBoost",
        "gMOBASkillSouthLongAimYReachBoost",
        "gMOBASkillShortAimNorthScale",
        "gMOBASkillShortAimSouthScale",
        "gMOBASkillShortAimNorthFadeEnd",
        "gMOBASkillShortAimSouthFadeEnd",
        "gMOBASkillShortAimRotationBoostDegrees",
        "gMOBASkillShortAimRotationFadeEnd",
        "gMOBASkillSpaceHoldThresholdMs",
        "gMOBASkillCorrectX",
        "gMOBASkillCorrectXDown",
        "gMOBASkillCorrectXStart",
        "gMOBASkillCorrectXFull",
        "gMOBASkillCorrectXEnd",
        "gMOBASkillCorrectXDownStart",
        "gMOBASkillCorrectXDownFull",
        "gMOBASkillCorrectXDownEnd",
        "gMOBASkillCorrectXVerticalFadeStart",
        "gMOBASkillCorrectXVerticalFadeEnd",
        "gMOBASkillCorrectXUpVerticalFadeStart",
        "gMOBASkillCorrectXUpVerticalFadeEnd",
        "gMOBASkillCorrectY",
        "gMOBASkillCorrectYDown",
        "gMOBASkillCorrectYStart",
        "gMOBASkillCorrectYFull",
        "gMOBASkillCorrectYEnd",
        "gMOBASkillCorrectYDownStart",
        "gMOBASkillCorrectYDownFull",
        "gMOBASkillCorrectYDownEnd",
        "gMOBASkillCorrectYVerticalFadeStart",
        "gMOBASkillCorrectYVerticalFadeEnd",
        "gMOBASkillCorrectXShortAimBoost",
        "gMOBASkillCorrectXShortAimBoostSouth",
        "gMOBASkillCorrectXShortAimBoostLengthStart",
        "gMOBASkillCorrectXShortAimBoostLengthEnd",
        "gMOBASkillCorrectYUpBoost",
        "gMOBASkillCorrectYShortAimBoostSouth",
        "gMOBASkillCorrectYShortAimBoostSouthLengthStart",
        "gMOBASkillCorrectYShortAimBoostSouthLengthEnd",
        "gMOBASkillCorrectYUpBoostLengthStart",
        "gMOBASkillCorrectYUpBoostLengthEnd",
        "gMOBASkillCorrectYShortAimBoostSouthLength",
        "gMOBASkillCorrectYUpBoostLength",
        "gMOBASkillCorrectXShortAimBoostLength",
        "gImgdFilterOnePixelTextures",
        "gMOBASkillAimYBiasScaleStartPercent",
        "gMOBASkillAimYBiasScaleEndPercent",
        "gMOBASkillAimYBiasMinScale",
        "gMOBASkillCorrectYReferenceLengthPercent",
        "gMOBASkillCorrectYMinDistanceScale",
        "gMOBASkillAimFovXScale",
        "gMOBASkillAimYOffsetPercent",
        "gMOBASkillCorrectXShortAimBoostStart",
        "gMOBASkillCorrectXShortAimBoostFull",
        "gMOBASkillCorrectXShortAimBoostEnd",
        "gMOBASkillCorrectYUpBoostStart",
        "gMOBASkillCorrectYUpBoostEnd",
        "gDpadFullExtensionEnabled",
        "gDpadDirectionSmoothingFactor",
        "gDpadZeroHoldMs",
        "gDpadKeyboardZeroHoldMs",
        "gDpadAimRelativeEnabled",
    ];

    internal static readonly IReadOnlyList<WrapperStringSettingDefinition> WrapperStringSettings =
    [
        new("gImgdCustomTextureResolutions", "430x766"),
        new("gCustomCursorMousePath", ""),
        new("gCustomCursorMobaPath", "D:\\Downloads\\xhairs\\ninenines\\thickgreenblackoutline.ani"),
        new("gCustomCursorMobaRightPath", "D:\\Downloads\\xhairs\\ninenines\\thickgreenblackoutline_ONon.ani"),
        new("gCustomCursorBlankPath", ""),
    ];

    internal static string SerializeNode(JsonNode node) =>
        node.ToJsonString(JsonOptions);

    internal static string FormatDouble(double value) =>
        value.ToString("G", CultureInfo.InvariantCulture);
}
