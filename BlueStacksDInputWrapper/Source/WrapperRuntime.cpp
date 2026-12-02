#include "WrapperRuntime.h"
#include "Configuration.h"
#include "ImgdHooks.h"

BlueStacksApplyCursorFn pOriginalBlueStacksApplyCursor = nullptr;

SetCursorFn pOriginalSetCursor = nullptr;

bool gImgdMatchDebugOutputEnabled = false;
int gImgdMinTextureSize = 64;
int gImgdDetectThrottleMs = 50;
bool gImgdNajiaFullTextureCrcEnabled = true;
HMODULE gHdPlayerModuleBase = nullptr;
bool gDebugConsoleEnabled = true;
std::atomic<bool> gSuppressEmulatorMouseWheel = false;

BlueStacksMouseInputFn pOriginalBlueStacksMouseInput = nullptr;

char __fastcall CustomBlueStacksMouseInput(HWND window, unsigned int eventType, const void* position, int delta) {
    constexpr unsigned int kMouseWheelEvent = 14;
    // Qt GUI wheel handling occurs before this emulator input callback.
    if (eventType == kMouseWheelEvent && gSuppressEmulatorMouseWheel.load()) {
        return 0;
    }
    return pOriginalBlueStacksMouseInput(window, eventType, position, delta);
}
bool gDebugConsoleAttached = false;
bool gHookResolutionErrorShown = false;
bool gCustomCursorEnabled = true;
bool gImageMarkerProbeEnabled = false;
uint32_t gImageMarkerProbeColor = 0x48E03400;
std::string gCustomCursorMousePath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline.ani)";
std::string gCustomCursorMobaPath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline.ani)";
std::string gCustomCursorMobaRightPath = R"(D:\Downloads\xhairs\ninenines\thickgreenblackoutline_ONon.ani)";
std::string gCustomCursorBlankPath;
std::string gImageMarkerProbeLogPath;
HCURSOR gCustomCursorMouseHandle = nullptr;
HCURSOR gCustomCursorMobaHandle = nullptr;
HCURSOR gCustomCursorMobaRightHandle = nullptr;
HCURSOR gCustomCursorBlankHandle = nullptr;
CRITICAL_SECTION gCustomCursorLock = {};
bool gCustomCursorLockInitialized = false;
LONG gActiveBlueStacksCursorRole = 0;
LONG gImageMarkerProbeCallLogCount = 0;
LONG gImageMarkerProbeMatchLogCount = 0;
DWORD gImageMarkerProbeLastCallLogTick = 0;

enum BlueStacksCursorRole {
    kBlueStacksCursorRoleMouse = 0,
    kBlueStacksCursorRoleMoba = 1,
    kBlueStacksCursorRoleMobaRight = 2,
    kBlueStacksCursorRoleBlank = 3,
};

HMODULE gWrapperModuleHandle = nullptr;
constexpr bool kStartupDiagnosticsEnabled = false;

void AppendStartupLogLine(const char* message) {
    if (!kStartupDiagnosticsEnabled) return;
    if (!message || message[0] == '\0') return;

    char path[MAX_PATH] = {};
    DWORD pathLength = GetTempPathA(MAX_PATH, path);
    if (pathLength == 0 || pathLength >= MAX_PATH) return;
    if (strcat_s(path, "bluestacks-dinput8-wrapper.log") != 0) return;

    HANDLE file = CreateFileA(
        path,
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME now = {};
    GetLocalTime(&now);

    char line[1536] = {};
    int count = sprintf_s(
        line,
        "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu %s",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds,
        GetCurrentProcessId(),
        GetCurrentThreadId(),
        message);

    if (count > 0) {
        size_t used = strnlen_s(line, sizeof(line));
        if (used == 0 || line[used - 1] != '\n') {
            strcat_s(line, "\r\n");
            used = strnlen_s(line, sizeof(line));
        }

        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(used), &written, nullptr);
    }

    CloseHandle(file);
}

double ClampDouble(double value, double minValue, double maxValue) {
    if (value < minValue) return minValue;
    if (value > maxValue) return maxValue;
    return value;
}

void DebugPrint(const char* format, ...) {
    char buf[1024] = {};
    va_list args;
    va_start(args, format);
    vsprintf_s(buf, format, args);
    va_end(args);

    if (gDebugConsoleAttached) {
        printf("%s", buf);
    }
    AppendStartupLogLine(buf);
    OutputDebugStringA(buf);
}

void SetupDebugConsole() {
    if (gDebugConsoleAttached) return;
    if (!AllocConsole()) return;

    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    SetConsoleTitleA("BlueStacks dinput8 hook debug");
    gDebugConsoleAttached = true;
    DebugPrint("BlueStacks dinput8 hook debug console attached\n");
}

void UpdateDebugConsoleVisibility() {
    if (gDebugConsoleEnabled) {
        SetupDebugConsole();
    } else if (gDebugConsoleAttached) {
        DebugPrint("BlueStacks dinput8 hook debug console detached\n");
        FreeConsole();
        gDebugConsoleAttached = false;
    }
}

std::wstring StringToWide(const std::string& text) {
    if (text.empty()) return {};

    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length == 0) {
        codePage = CP_ACP;
        flags = 0;
        length = MultiByteToWideChar(codePage, flags, text.c_str(), -1, nullptr, 0);
    }
    if (length == 0) return {};

    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(codePage, flags, text.c_str(), -1, wide.data(), length);
    wide.resize(static_cast<size_t>(length - 1));
    return wide;
}

bool HasCursorFileExtension(const std::string& path) {
    size_t dotPos = path.find_last_of('.');
    if (dotPos == std::string::npos) return false;

    std::string ext = path.substr(dotPos);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".cur" || ext == ".ani";
}

void DestroyCursorHandle(HCURSOR* handle) {
    if (*handle) {
        DestroyCursor(*handle);
        *handle = nullptr;
    }
}

void DestroyCustomCursorsLocked() {
    DestroyCursorHandle(&gCustomCursorMouseHandle);
    DestroyCursorHandle(&gCustomCursorMobaHandle);
    DestroyCursorHandle(&gCustomCursorMobaRightHandle);
    DestroyCursorHandle(&gCustomCursorBlankHandle);
}

HCURSOR LoadCustomCursorFile(const std::string& path, const char* roleName) {
    if (path.empty()) return nullptr;

    if (!HasCursorFileExtension(path)) {
        DebugPrint(
            "Custom cursor %s: unsupported file extension for %s; use .cur or .ani\n",
            roleName,
            path.c_str());
        return nullptr;
    }

    std::wstring widePath = StringToWide(path);
    HCURSOR handle = nullptr;
    if (!widePath.empty()) {
        handle = static_cast<HCURSOR>(LoadImageW(
            nullptr,
            widePath.c_str(),
            IMAGE_CURSOR,
            0,
            0,
            LR_LOADFROMFILE | LR_DEFAULTSIZE));
    }

    if (handle) {
        DebugPrint("Custom cursor %s loaded: %s\n", roleName, path.c_str());
    } else {
        DebugPrint(
            "Custom cursor %s: failed to load %s, GetLastError=%lu\n",
            roleName,
            path.c_str(),
            static_cast<unsigned long>(GetLastError()));
    }
    return handle;
}

void ReloadCustomCursors() {
    if (!gCustomCursorLockInitialized) return;

    EnterCriticalSection(&gCustomCursorLock);
    DestroyCustomCursorsLocked();

    if (gCustomCursorEnabled) {
        gCustomCursorMouseHandle = LoadCustomCursorFile(gCustomCursorMousePath, "mouse");
        gCustomCursorMobaHandle = LoadCustomCursorFile(gCustomCursorMobaPath, "moba");
        gCustomCursorMobaRightHandle = LoadCustomCursorFile(gCustomCursorMobaRightPath, "moba_right");
        gCustomCursorBlankHandle = LoadCustomCursorFile(gCustomCursorBlankPath, "blank");
    }

    LeaveCriticalSection(&gCustomCursorLock);
}

HCURSOR GetCustomCursorForRoleLocked(LONG role) {
    HCURSOR roleHandle = nullptr;
    switch (role) {
        case kBlueStacksCursorRoleMoba:
            roleHandle = gCustomCursorMobaHandle;
            break;
        case kBlueStacksCursorRoleMobaRight:
            roleHandle = gCustomCursorMobaRightHandle;
            break;
        case kBlueStacksCursorRoleBlank:
            roleHandle = gCustomCursorBlankHandle;
            break;
        case kBlueStacksCursorRoleMouse:
        default:
            roleHandle = gCustomCursorMouseHandle;
            break;
    }

    return roleHandle;
}

std::string ReadBlueStacksStdString(void* stringObj) {
    if (!stringObj) return {};

    auto* bytes = reinterpret_cast<uint8_t*>(stringObj);
    size_t length = *reinterpret_cast<size_t*>(bytes + 0x10);
    size_t capacity = *reinterpret_cast<size_t*>(bytes + 0x18);
    const char* data = capacity >= 0x10
        ? *reinterpret_cast<const char**>(bytes)
        : reinterpret_cast<const char*>(bytes);

    if (!data || length > 4096) return {};
    return std::string(data, length);
}

LONG IdentifyBlueStacksCursorRole(const std::string& style) {
    if (style == "moba") return kBlueStacksCursorRoleMoba;
    if (style == "moba_right") return kBlueStacksCursorRoleMobaRight;
    if (style == "blank") return kBlueStacksCursorRoleBlank;
    return kBlueStacksCursorRoleMouse;
}

void __fastcall CustomBlueStacksApplyCursor(void* styleStringObj) {
    std::string style = ReadBlueStacksStdString(styleStringObj);
    LONG role = IdentifyBlueStacksCursorRole(style);
    InterlockedExchange(&gActiveBlueStacksCursorRole, role);

    if (pOriginalBlueStacksApplyCursor) {
        pOriginalBlueStacksApplyCursor(styleStringObj);
    }
}

HCURSOR WINAPI CustomSetCursor(HCURSOR cursor) {
    if (!pOriginalSetCursor) {
        return cursor;
    }

    HCURSOR cursorToSet = cursor;
    if (cursor && gCustomCursorLockInitialized) {
        EnterCriticalSection(&gCustomCursorLock);
        HCURSOR customCursor = gCustomCursorEnabled
            ? GetCustomCursorForRoleLocked(InterlockedCompareExchange(&gActiveBlueStacksCursorRole, 0, 0))
            : nullptr;
        if (customCursor) {
            cursorToSet = customCursor;
        }
        HCURSOR previous = pOriginalSetCursor(cursorToSet);
        LeaveCriticalSection(&gCustomCursorLock);
        return previous;
    }

    return pOriginalSetCursor(cursorToSet);
}

void ReportHookResolutionError(const char* targetName, const char* detail) {
    char buf[512] = {};
    sprintf_s(
        buf,
        "BlueStacks dinput8 hook: %s. %s\n"
        "The affected wrapper feature will be disabled to avoid crashing BlueStacks.",
        targetName,
        detail ? detail : "");
    DebugPrint("%s\n", buf);

    if (!gHookResolutionErrorShown) {
        gHookResolutionErrorShown = true;
        MessageBoxA(
            nullptr,
            buf,
            "BlueStacks wrapper offset mismatch",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
}

// ========================================================================
// 4. LIVE KMM CFG RELOAD
// ========================================================================
// BlueStacks 5.22.291.1008 (HD-Player.exe, image base 0x140000000).
//   g_QVariant_metaTypeInterface (.data)  = VA 0x14199F2E0 (RVA 0x199F2E0)
//   g_kmm_state (.data)                   = VA 0x141A01860 (RVA 0x1A01860)

constexpr const char* kBrawlStarsPackageName = "com.supercell.brawlstars";

FARPROC ResolveQtCoreExport(const char* procName) {
    HMODULE qtCoreModule = GetModuleHandleA("Qt6Core.dll");
    if (!qtCoreModule) {
        qtCoreModule = GetModuleHandleA("Qt5Core.dll");
    }
    return qtCoreModule ? GetProcAddress(qtCoreModule, procName) : nullptr;
}

bool GetFileWriteTime(const std::string& path, FILETIME* writeTime) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) return false;
    *writeTime = data.ftLastWriteTime;
    return true;
}

bool FileTimesDiffer(const FILETIME& left, const FILETIME& right) {
    return CompareFileTime(&left, &right) != 0;
}

std::string GetBlueStacksDataRoot() {
    char value[MAX_PATH] = {};
    DWORD valueSize = sizeof(value);
    HKEY key = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\BlueStacks_nxt", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD type = 0;
        if (RegQueryValueExA(key, "UserDefinedDir", nullptr, &type, reinterpret_cast<LPBYTE>(value), &valueSize) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) &&
            value[0] != '\0') {
            RegCloseKey(key);
            return value;
        }
        RegCloseKey(key);
    }
    return "C:\\ProgramData\\BlueStacks_nxt";
}

std::string GetBrawlStarsLiveCfgPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\InputMapper\\UserFiles\\" + kBrawlStarsPackageName + ".cfg";
}

std::string GetLiveUserFilesFolder() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\InputMapper\\UserFiles";
}

std::string GetWrapperCfgPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\dinput8-config.json";
}

std::string GetDefaultImageMarkerProbeLogPath() {
    std::string root = GetBlueStacksDataRoot();
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) {
        root.pop_back();
    }
    return root + "\\Engine\\UserData\\dinput8-image-marker-probe.log";
}

std::string GetImageMarkerProbeLogPath() {
    if (!gImageMarkerProbeLogPath.empty()) {
        return gImageMarkerProbeLogPath;
    }
    return GetDefaultImageMarkerProbeLogPath();
}

void AppendImageMarkerProbeLogLine(const char* line) {
    if (!line || line[0] == '\0') return;

    std::string path = GetImageMarkerProbeLogPath();
    HANDLE file = CreateFileA(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }

    DWORD written = 0;
    DWORD length = static_cast<DWORD>(std::strlen(line));
    WriteFile(file, line, length, &written, nullptr);
    CloseHandle(file);
}

void LogImageMarkerProbeCall(
    void* callerReturnAddress,
    ImgdState* state,
    int mode,
    int p4,
    uint32_t mc,
    void* idxData,
    uint32_t idxType,
    int stride) {

    if (!gImageMarkerProbeEnabled || mc != gImageMarkerProbeColor || !state) return;

    LONG count = InterlockedIncrement(&gImageMarkerProbeCallLogCount);
    DWORD now = GetTickCount();
    if (count > 50 && now - gImageMarkerProbeLastCallLogTick < 1000) {
        return;
    }
    gImageMarkerProbeLastCallLogTick = now;

    char line[768] = {};
    sprintf_s(
        line,
        "CALL tick=%lu count=%ld caller=%p state=%p mode=%d p4=%d mc=0x%08X cursor=%u maxVerts=%d stride=%d comp=%d type=0x%X flag=0x%02X idxStruct=%p idxData=%p idxType=0x%X colorBuf=%p\n",
        static_cast<unsigned long>(now),
        static_cast<long>(count),
        callerReturnAddress,
        state,
        mode,
        p4,
        mc,
        state->cursor,
        state->maxVerts,
        stride,
        state->compCount,
        state->type,
        state->flag,
        state->idxStruct,
        idxData,
        idxType,
        state->colorBuf);
    AppendImageMarkerProbeLogLine(line);
}

bool IsReadableRange(const void* address, size_t length) {
    if (!address || length == 0) return false;

    uintptr_t current = reinterpret_cast<uintptr_t>(address);
    uintptr_t end = current + length;
    if (end < current) return false;

    while (current < end) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<const void*>(current), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }

        if (mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }

        uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= current) return false;
        current = regionEnd;
    }

    return true;
}

bool SafeCopyMemory(const void* source, void* destination, size_t length) {
    if (!destination || !IsReadableRange(source, length)) return false;

    __try {
        memcpy(destination, source, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
