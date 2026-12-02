#include "ImgdHooks.h"
#include "WrapperRuntime.h"

// ========================================================================
// 3b. IMGD TEXTURE SIZE FILTER + MATCH DESCRIPTOR DEBUG
// ========================================================================
// BlueStacks 5.22.291.1008 (HD-Player.exe, image base 0x140000000).
//
// The imgdOn* functions only maintain the image-detect CRC table; the real GL
// upload happens in BlueStacks' GL layer. Returning early therefore stops tiny
// textures (e.g. "1536 X 1") from entering image detection without affecting
// rendering.
//
// imgdImageDetect inserts each matched descriptor into its matched-image map by
// calling stdUnorderedMapFindOrAdd at 0x14040DB58. The descriptor pointer is
// the 3rd argument (r8) and the return address is 0x14040DB5D. This fires for
// both the TextureCRC path and the DetectColor path, unlike the matcher hook.

int EffectiveImgdMinTextureSize() {
    return gImgdMinTextureSize > 4 ? gImgdMinTextureSize : 4;
}

using ImgdTextureResolutions = std::vector<std::pair<unsigned int, unsigned int>>;
std::atomic<std::shared_ptr<const ImgdTextureResolutions>> gImgdCustomTextureResolutions;
unsigned int gImgdAtlasSize = 2048;

bool ShouldSkipImgdTexture(unsigned int width, unsigned int height) {
    if (width == height && (width == 2048 || width == 4096)) {
        return width != gImgdAtlasSize;
    }
    auto resolutions = gImgdCustomTextureResolutions.load();
    return std::find(resolutions->begin(), resolutions->end(), std::pair{width, height}) == resolutions->end();
}

ImgdOnTexImage2DFn pOriginalImgdOnTexImage2D = nullptr;
ImgdOnTexSubImage2DFn pOriginalImgdOnTexSubImage2D = nullptr;
ImgdOnCompressedTexImage2DFn pOriginalImgdOnCompressedTexImage2D = nullptr;
ImgdOnCompressedTexSubImage2DFn pOriginalImgdOnCompressedTexSubImage2D = nullptr;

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
    int64_t pixels) {

    if (ShouldSkipImgdTexture(width, height) || !pOriginalImgdOnTexImage2D) {
        return 0;
    }

    return pOriginalImgdOnTexImage2D(
        texture,
        target,
        level,
        internalformat,
        width,
        height,
        border,
        format,
        type,
        pixels);
}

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
    int64_t pixels) {

    if (ShouldSkipImgdTexture(width, height) || !pOriginalImgdOnTexSubImage2D) {
        return 0;
    }

    return pOriginalImgdOnTexSubImage2D(
        texture,
        target,
        level,
        xoffset,
        yoffset,
        width,
        height,
        format,
        type,
        pixels);
}

void __fastcall CustomImgdOnCompressedTexImage2D(
    uint64_t texture,
    int target,
    int level,
    int64_t internalformat,
    int width,
    int height,
    int border,
    int imageSize,
    char* data) {

    if (ShouldSkipImgdTexture(
            static_cast<unsigned int>(width > 0 ? width : 0),
            static_cast<unsigned int>(height > 0 ? height : 0)) ||
        !pOriginalImgdOnCompressedTexImage2D) {
        return;
    }

    pOriginalImgdOnCompressedTexImage2D(
        texture,
        target,
        level,
        internalformat,
        width,
        height,
        border,
        imageSize,
        data);
}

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
    char* data) {

    if (ShouldSkipImgdTexture(
            static_cast<unsigned int>(width > 0 ? width : 0),
            static_cast<unsigned int>(height > 0 ? height : 0)) ||
        !pOriginalImgdOnCompressedTexSubImage2D) {
        return;
    }

    pOriginalImgdOnCompressedTexSubImage2D(
        texture,
        target,
        level,
        xoffset,
        yoffset,
        width,
        height,
        format,
        imageSize,
        data);
}

// BlueStacks 5.22.291.1008 (HD-Player.exe, image base 0x140000000).
// The detection re-arm interval is an immediate in `cmp rcx, 30D40h`
// (200000 us = 200 ms) at RVA 0x40F984; the immediate starts at RVA 0x40F987.
constexpr uintptr_t kImgdOnFrameEndRva = 0x40F8F0;
constexpr size_t kImgdOnFrameEndScanBytes = 0x100;
constexpr size_t kImgdOnFrameEndThrottleCmpOffset = 0x94;
constexpr uint32_t kImgdDetectThrottleDefaultUs = 200000;

uint8_t* gImgdDetectThrottleImmAddress = nullptr;

uint8_t* FindImgdDetectThrottleImmediate() {
    if (gImgdDetectThrottleImmAddress) {
        return gImgdDetectThrottleImmAddress;
    }
    if (!gHdPlayerModuleBase) {
        return nullptr;
    }

    // Locate imgdOnFrameEnd by its prologue, then look for the default
    // 200000 us compare immediate. The compare is the only one in the function.
    const std::vector<int> frameEndSig = {
        0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
        0x4C, 0x8B, 0x00, 0x49, 0x8B, 0xD0, 0x49, 0x8B, 0x40, 0x08,
        0x80, 0x78, 0x19, 0x00, 0x75, 0x1D, 0x0F, 0x1F, 0x44, 0x00, 0x00,
        0x48, 0x39, 0x48, 0x20, 0x73, 0x06, 0x48, 0x8B, 0x40, 0x10
    };
    uintptr_t frameEnd = FindPattern(gHdPlayerModuleBase, frameEndSig);
    if (frameEnd) {
        uint8_t* code = reinterpret_cast<uint8_t*>(frameEnd);
        for (size_t offset = 0; offset + 7 <= kImgdOnFrameEndScanBytes; ++offset) {
            if (code[offset] != 0x48 || code[offset + 1] != 0x81 ||
                code[offset + 2] != 0xF9) {
                continue;
            }

            uint32_t immediate = 0;
            memcpy(&immediate, code + offset + 3, sizeof(immediate));
            if (immediate == kImgdDetectThrottleDefaultUs) {
                gImgdDetectThrottleImmAddress = code + offset + 3;
                return gImgdDetectThrottleImmAddress;
            }
        }
    }

    // Require the verified compare and its default immediate at the fallback RVA.
    constexpr uintptr_t compareRva = kImgdOnFrameEndRva + kImgdOnFrameEndThrottleCmpOffset;
    constexpr uint8_t compareBytes[] = {0x48, 0x81, 0xF9, 0x40, 0x0D, 0x03, 0x00};
    if (IsRvaInsideModule(gHdPlayerModuleBase, compareRva + sizeof(compareBytes) - 1)) {
        auto* cmpHint = reinterpret_cast<uint8_t*>(gHdPlayerModuleBase) + compareRva;
        if (std::memcmp(cmpHint, compareBytes, sizeof(compareBytes)) == 0) {
            gImgdDetectThrottleImmAddress = cmpHint + 3;
            return gImgdDetectThrottleImmAddress;
        }
    }

    return nullptr;
}

void ApplyImgdDetectThrottleSetting() {
    if (!gHdPlayerModuleBase) {
        return;
    }

    uint8_t* immAddress = FindImgdDetectThrottleImmediate();
    if (!immAddress) {
        DebugPrint(
            "Imgd detect throttle: imgdOnFrameEnd throttle compare was not found; leaving BlueStacks default\n");
        return;
    }

    int throttleMs = std::clamp(gImgdDetectThrottleMs, 0, kImgdDetectThrottleMaxMs);
    uint32_t micros = static_cast<uint32_t>(throttleMs) * 1000u;
    uint32_t currentMicros = 0;
    memcpy(&currentMicros, immAddress, sizeof(currentMicros));
    if (currentMicros == micros) {
        return;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(
            immAddress,
            sizeof(micros),
            PAGE_EXECUTE_READWRITE,
            &oldProtect)) {

        DebugPrint(
            "Imgd detect throttle: VirtualProtect failed (error %lu)\n",
            static_cast<unsigned long>(GetLastError()));
        return;
    }

    memcpy(immAddress, &micros, sizeof(micros));
    DWORD restoreProtect = 0;
    VirtualProtect(immAddress, sizeof(micros), oldProtect, &restoreProtect);
    FlushInstructionCache(GetCurrentProcess(), immAddress, sizeof(micros));

    DebugPrint(
        "Imgd detect throttle set to %d ms (was %lu us)\n",
        throttleMs,
        static_cast<unsigned long>(currentMicros));
}

std::string_view TrimImgdSetting(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
        return {};
    }
    return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

unsigned int ParseImgdPositiveNumber(std::string_view text) {
    text = TrimImgdSetting(text);
    if (text.empty()) {
        return 0;
    }
    unsigned int value = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end ? value : 0;
}

void SetImgdCustomTextureResolutions(std::string_view setting) {
    auto resolutions = std::make_shared<ImgdTextureResolutions>();
    while (!setting.empty()) {
        const auto separator = setting.find(',');
        const auto resolution = setting.substr(0, separator);
        const auto axis = resolution.find_first_of("xX");
        if (axis != std::string_view::npos) {
            const unsigned int width = ParseImgdPositiveNumber(resolution.substr(0, axis));
            const unsigned int height = ParseImgdPositiveNumber(resolution.substr(axis + 1));
            if (width && height && !(width == height && (width == 2048 || width == 4096))) {
                resolutions->emplace_back(width, height);
            }
        }
        if (separator == std::string_view::npos) {
            break;
        }
        setting.remove_prefix(separator + 1);
    }
    gImgdCustomTextureResolutions.store(std::move(resolutions));
}

ImgdRamSetting ReadImgdInstanceRam(const std::string& confPath) {
    std::string instance;
    constexpr std::wstring_view instanceOption = L"--instance";
    constexpr std::wstring_view instancePrefix = L"--instance=";
    int count = 0;
    if (auto args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) {
            std::wstring_view argument = args[i];
            std::wstring_view name;
            if (argument == instanceOption && i + 1 < count) {
                name = args[i + 1];
            } else if (argument.starts_with(instancePrefix)) {
                name = argument.substr(instancePrefix.size());
            }
            if (!name.empty()) {
                const int nameLength = static_cast<int>(name.size());
                const int utf8Length = WideCharToMultiByte(
                    CP_UTF8, 0, name.data(), nameLength, nullptr, 0, nullptr, nullptr);
                if (utf8Length > 0) {
                    instance.resize(utf8Length);
                    WideCharToMultiByte(
                        CP_UTF8, 0, name.data(), nameLength, instance.data(), utf8Length, nullptr, nullptr);
                }
                break;
            }
        }
        LocalFree(args);
    }

    const std::string instanceKey = "bst.instance." + instance + ".ram";
    ImgdRamSetting defaultRam;
    ImgdRamSetting singleInstanceRam;
    int configuredInstances = 0;
    std::ifstream conf(confPath);
    if (!conf) {
        return {0, "configuration could not be opened"};
    }
    for (std::string line; std::getline(conf, line);) {
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const auto key = TrimImgdSetting(std::string_view(line).substr(0, equals));
        auto value = TrimImgdSetting(std::string_view(line).substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        const unsigned int ramMb = ParseImgdPositiveNumber(value);
        if (!ramMb) {
            continue;
        }
        if (!instance.empty() && key == instanceKey) {
            return {ramMb, instanceKey};
        }
        if (key == "bst.fresh_cpu_ram") {
            defaultRam = {ramMb, std::string(key)};
        } else if (key.starts_with("bst.instance.") && key.ends_with(".ram")) {
            singleInstanceRam = {ramMb, std::string(key)};
            ++configuredInstances;
        }
    }
    if (instance.empty() && configuredInstances == 1) {
        return singleInstanceRam;
    }
    return defaultRam.ramMb ? defaultRam : ImgdRamSetting{0, "no usable RAM setting found"};
}

void ApplyImgdNajiaFullTextureCrcSetting() {
    if (!gHdPlayerModuleBase) {
        return;
    }

    // HD-Player 5.22.291.1008, imgdUpdateTextureCRC. When the Brawl Stars
    // flag is set, the dump-package length decides whether to apply the
    // atlas-size filter. Jump directly to the existing full CRC calculation.
    constexpr uintptr_t gateRva = 0x411259;
    constexpr size_t branchOffset = 14;
    constexpr uint8_t conditionalJump = 0x75;
    constexpr uint8_t unconditionalJump = 0xEB;
    constexpr uint8_t gateBytes[] = {
        0x80, 0xB8, 0x80, 0x00, 0x00, 0x00, 0x00, 0x74, 0x21,
        0x48, 0x83, 0x78, 0x70, 0x00, conditionalJump, 0x1A,
        0x81, 0xFE, 0x00, 0x08, 0x00, 0x00, 0x75, 0x06, 0x3B, 0xFE,
        0x74, 0x0E, 0xEB, 0x1A, 0x81, 0xFE, 0x00, 0x10, 0x00, 0x00,
        0x75, 0x12, 0x3B, 0xFE, 0x75, 0x0E, 0x48, 0x63, 0xD3
    };
    auto* gate = reinterpret_cast<uint8_t*>(gHdPlayerModuleBase) + gateRva;
    if (!IsRvaInsideModule(gHdPlayerModuleBase, gateRva + sizeof(gateBytes) - 1) ||
        memcmp(gate, gateBytes, branchOffset) != 0 ||
        memcmp(gate + branchOffset + 1, gateBytes + branchOffset + 1,
               sizeof(gateBytes) - branchOffset - 1) != 0 ||
        (gate[branchOffset] != conditionalJump && gate[branchOffset] != unconditionalJump)) {
        DebugPrint("Najia full texture CRC: unsupported HD-Player code layout\n");
        return;
    }

    uint8_t* branch = gate + branchOffset;
    const uint8_t desired = gImgdNajiaFullTextureCrcEnabled ? unconditionalJump : conditionalJump;
    if (*branch == desired) {
        return;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(branch, 1, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        DebugPrint("Najia full texture CRC: VirtualProtect failed (error %lu)\n", GetLastError());
        return;
    }

    // Both jumps use the same displacement, so only the opcode changes.
    *reinterpret_cast<volatile uint8_t*>(branch) = desired;
    FlushInstructionCache(GetCurrentProcess(), branch, 1);
    DWORD previousProtect = 0;
    if (!VirtualProtect(branch, 1, oldProtect, &previousProtect)) {
        DebugPrint("Najia full texture CRC: failed to restore page protection (error %lu)\n", GetLastError());
    }
    DebugPrint("Najia full texture CRC %s\n", gImgdNajiaFullTextureCrcEnabled ? "enabled" : "disabled");
}
