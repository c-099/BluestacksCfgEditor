#include "Configuration.h"
#include "ImgdHooks.h"
#include "InputHooks.h"
#include "WrapperRuntime.h"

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
    // BlueStacks 5.22.291.1008: Imgd_FindColorMarkerTriangle = RVA 0x414D70.
    // ImgdState layout: indexStream+0x00, colorBuffer+0x08,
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

        // Include the stack-cookie setup and following instruction to distinguish
        // the cursor applicator from functions with the same stack prologue.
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

        // ImapRtDpad, verified against HD-Player 5.22.291.1008.
        constexpr uintptr_t dpadVtableRva = 0x1C34168;
        constexpr uintptr_t dpadDestroyRva = 0xDA0910;
        constexpr uintptr_t dpadKeyEventRva = 0xDA1BF0;
        const auto* dpadVtable = reinterpret_cast<const uintptr_t*>(inputBase + dpadVtableRva);
        if (pOriginalImapBindingsHeld
            && IsRvaInsideModule(hMod, dpadVtableRva + 2 * sizeof(uintptr_t) - 1)
            && dpadVtable[0] == inputBase + dpadDestroyRva
            && dpadVtable[1] == inputBase + dpadKeyEventRva
            && inputMatches(dpadDestroyRva, {
                0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xDA,
                0x48, 0x8B, 0xF9, 0xE8, 0xFC, 0xC1, 0x6C, 0xFF, 0xF6, 0xC3, 0x01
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

        constexpr uintptr_t dpadTickRva = 0xDA2F00;
        constexpr uintptr_t moveTouchRva = 0x465AE0;
        constexpr uintptr_t flushTouchesRva = 0x465F70;
        if (pOriginalDpadKeyEvent
            && IsRvaInsideModule(hMod, kInputMapperStatePtrRva + sizeof(void*) - 1)
            && IsRvaInsideModule(hMod, dpadVtableRva + 5 * sizeof(uintptr_t) - 1)
            && dpadVtable[4] == inputBase + dpadTickRva
            && inputMatches(dpadTickRva, {
                0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18,
                0x48, 0x89, 0x78, 0x20, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xA0, 0, 0, 0
            })
            && inputMatches(moveTouchRva, {0x40, 0x57, 0x48, 0x83, 0xEC, 0x10, 0x66, 0x48, 0x0F, 0x6E, 0xEA})
            && inputMatches(flushTouchesRva, {0x80, 0x3D, 0x99, 0x5B, 0xB0, 0x01, 0x00, 0x74, 0x45})) {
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

        // BlueStacks 5.22.291.1008: ImapMOBASkillComputeAimCoords = RVA 0x47A470.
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
                constexpr uintptr_t skillMouseEventRva = 0xDAF110;
                constexpr uintptr_t skillGamepadEventRva = 0xDADE10;
                constexpr uintptr_t releaseSkillTouchRva = 0x47DC70;
                constexpr uintptr_t setActiveSkillRva = 0x47E9D0;
                constexpr uintptr_t tapKeyEventRva = 0x481760;
                constexpr uintptr_t tapRepeatKeyEventRva = 0xD9FA30;
                constexpr uintptr_t skillVtableRva = 0x1C34520;
                constexpr uintptr_t touchPositionsRva = 0x1F6BA80;
                constexpr uintptr_t touchActiveRva = 0x1F6BB00;
                auto* keyEvent = reinterpret_cast<void*>(base + kMOBASkillKeyEventRva);
                if (aimFunc == base + kMOBASkillComputeAimCoordsRva
                    && IsRvaInsideModule(hMod, kInputMapperStatePtrRva + sizeof(void*) - 1)
                    && std::memcmp(keyEvent, keyEventSignature, sizeof(keyEventSignature)) == 0) {
                    gInputMapperStatePtr = reinterpret_cast<const uint8_t* const*>(
                        base + kInputMapperStatePtrRva);

                    constexpr uintptr_t startSkillTouchRva = 0x4784A0;
                    constexpr uintptr_t windowStateRva = 0x1F674E8;
                    // Validate the touch-start function and the mouse handler's render-window lookup.
                    if (inputMatches(startSkillTouchRva, {
                            0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30,
                            0x48, 0x8B, 0x05, 0xB7, 0x35, 0xAF, 0x01, 0x48, 0x8B, 0xD9})
                        && inputMatches(0x116687, {
                            0x48, 0x8B, 0x15, 0x5A, 0x0E, 0xE5, 0x01,
                            0x48, 0x3B, 0xBA, 0x10, 0x01, 0x00, 0x00})
                        && IsRvaInsideModule(hMod, windowStateRva + sizeof(void*) - 1)) {
                        gMOBASkillWindowStatePtr = reinterpret_cast<const uint8_t* const*>(base + windowStateRva);
                        const auto startHookStatus = MH_CreateHook(reinterpret_cast<void*>(base + startSkillTouchRva),
                            &CustomStartMOBASkillTouch, reinterpret_cast<void**>(&pOriginalStartMOBASkillTouch));
                        if (startHookStatus != MH_OK) LogHookError("MH_CreateHook CustomStartMOBASkillTouch", startHookStatus);
                    }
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
                        if (pOriginalMOBASkillTick
                            && IsRvaInsideModule(hMod, skillVtableRva + 4 * sizeof(void*) - 1)
                            && IsRvaInsideModule(hMod, touchActiveRva + 15)
                            && reinterpret_cast<void* const*>(base + skillVtableRva)[1] == keyEvent
                            && reinterpret_cast<uintptr_t const*>(base + skillVtableRva)[2] == base + skillMouseEventRva
                            && reinterpret_cast<uintptr_t const*>(base + skillVtableRva)[3] == base + skillGamepadEventRva
                            && inputMatches(skillMouseEventRva, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x8B, 0x81, 0x30, 0x01, 0x00, 0x00})
                            && inputMatches(skillGamepadEventRva, {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8D, 0xB9, 0x64, 0x01, 0x00, 0x00})
                            && inputMatches(moveTouchRva, {0x40, 0x57, 0x48, 0x83, 0xEC, 0x10, 0x66, 0x48, 0x0F, 0x6E, 0xEA, 0x48, 0x8D, 0x3D, 0x0E, 0xA5, 0xB9, 0xFF})
                            && inputMatches(flushTouchesRva, {0x80, 0x3D, 0x99, 0x5B, 0xB0, 0x01, 0x00, 0x74, 0x45, 0xC6, 0x05, 0x90, 0x5B, 0xB0, 0x01, 0x00, 0x4C, 0x8D, 0x05, 0x79, 0x5B, 0xB0, 0x01, 0x33, 0xC0, 0x48, 0x8D, 0x0D, 0xF0, 0x5A, 0xB0, 0x01})
                            && inputMatches(releaseSkillTouchRva, {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0x89, 0x08, 0x01, 0x00, 0x00})
                            && inputMatches(setActiveSkillRva, {0x48, 0x8B, 0x05, 0x91, 0xD0, 0xAE, 0x01, 0x48, 0x85, 0xC9, 0x74, 0x13, 0xC6, 0x40, 0x19})) {
                            pMoveTouch = reinterpret_cast<MoveTouchFn>(base + moveTouchRva);
                            pFlushTouches = reinterpret_cast<void (*)()>(base + flushTouchesRva);
                            pReleaseSkillTouch = reinterpret_cast<SkillTouchFn>(base + releaseSkillTouchRva);
                            pSetActiveSkill = reinterpret_cast<SkillTouchFn>(base + setActiveSkillRva);
                            gImapTouchPositions = reinterpret_cast<uint8_t*>(base + touchPositionsRva);
                            gImapTouchActive = reinterpret_cast<const uint8_t*>(base + touchActiveRva);
                            status = MH_CreateHook(reinterpret_cast<void*>(base + skillMouseEventRva), &CustomMOBASkillMouseEvent,
                                reinterpret_cast<void**>(&pOriginalMOBASkillMouseEvent));
                            if (status != MH_OK) LogHookError("MH_CreateHook CustomMOBASkillMouseEvent", status);
                            status = MH_CreateHook(reinterpret_cast<void*>(base + skillGamepadEventRva), &CustomMOBASkillGamepadEvent,
                                reinterpret_cast<void**>(&pOriginalMOBASkillGamepadEvent));
                            if (status != MH_OK) LogHookError("MH_CreateHook CustomMOBASkillGamepadEvent", status);
                            if (pOriginalMOBASkillMouseEvent && pOriginalMOBASkillGamepadEvent) {
                                gMOBASkillVtable = reinterpret_cast<const void*>(base + skillVtableRva);
                            }

                            const std::initializer_list<uint8_t> tapSignature{
                                0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
                                0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0xC0, 0, 0, 0
                            };
                            if (inputMatches(tapKeyEventRva, tapSignature)) {
                                status = MH_CreateHook(reinterpret_cast<void*>(base + tapKeyEventRva), &CustomTapKeyEvent,
                                    reinterpret_cast<void**>(&pOriginalTapKeyEvent));
                                if (status != MH_OK) LogHookError("MH_CreateHook CustomTapKeyEvent", status);
                            }
                            if (inputMatches(tapRepeatKeyEventRva, tapSignature)) {
                                status = MH_CreateHook(reinterpret_cast<void*>(base + tapRepeatKeyEventRva), &CustomTapRepeatKeyEvent,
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

        // Used by the color matcher to fetch Najia's slot-2 stream.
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
