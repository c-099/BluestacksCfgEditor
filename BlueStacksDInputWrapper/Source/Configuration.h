#pragma once

#include "WrapperPlatform.h"

inline constexpr uintptr_t kKmmSetSchemeByNameRva = 0x4B78C0;

inline constexpr uintptr_t kKmmLoadPackageCfgRva = 0x4B0250;

inline constexpr uintptr_t kKmmSetActiveCfgRva = 0x4B7500;

inline constexpr uintptr_t kKmmDestroyCfgRva = 0x4A8BB0;

inline constexpr uintptr_t kQtInvokeQVariantMethodRva = 0x34230;

inline constexpr uintptr_t kQVariantMetaTypeInterfaceRva = 0x1F012E0;

inline constexpr uintptr_t kKmmGlobalStatePtrRva = 0x1F6BCD0;

inline constexpr const char* kQStringDtorSymbol = "??1QString@@QEAA@XZ";

inline constexpr const char* kQStringFromStdStringSymbol = "?fromStdString@QString@@SA?AV1@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z";

inline constexpr const char* kQVariantDtorSymbol = "??1QVariant@@QEAA@XZ";

inline constexpr const char* kQVariantFromQStringSymbol = "??0QVariant@@QEAA@AEBVQString@@@Z";

using KmmSetSchemeByNameFn = unsigned int (*)(const std::string*);

using KmmLoadPackageCfgFn = void* (*)(void*, const std::string*);

using KmmSetActiveCfgFn = __int64 (*)(void*, char);

using KmmDestroyCfgFn = void (*)(void*);

using QStringFromStdStringFn = void* (*)(void*, const std::string*);

using QStringDtorFn = void (*)(void*);

using QVariantFromQStringFn = void* (*)(void*, const void*);

using QVariantDtorFn = void (*)(void*);

using QtInvokeQVariantMethodFn = __int64 (*)(uintptr_t, const char*, void*);

struct QtQVariantInvokeArg {
    void* metaTypeInterface;
    const char* typeName;
    void* value;
};

struct ReloadMarkerState {
    std::string reloadPath;
    std::string cfgPath;
    std::string packageName;
    FILETIME writeTime = {};
};

struct KmmLiveReloadStartup {
    HMODULE module = nullptr;
    FILETIME wrapperWriteTime = {};
    bool hasLoadedWrapperWriteTime = false;
};

extern CRITICAL_SECTION gDesiredCfgLock;
extern bool gDesiredCfgLockInitialized;
std::vector<ReloadMarkerState> DiscoverReloadMarkers();
const ReloadMarkerState* FindReloadMarkerState(
    const std::vector<ReloadMarkerState>& markers,
    const std::string& reloadPath);
bool ReadWholeFile(const std::string& path, std::string* contents);
void RememberEditorSavedCfg(const std::string& cfgPath, const std::string& packageName);
void RestoreEditorSavedCfgs();
void RestoreEditorSavedCfgsOnProcessDetach();
bool ExtractSelectedSchemeNameFromCfg(const std::string& cfgPath, std::string* schemeName);
bool SetSelectedSchemeAndToastSafely(
    HMODULE hdPlayerModule,
    KmmSetSchemeByNameFn setSchemeByNameFn,
    const std::string& schemeName);

bool LoadWrapperSettingsFromFile(const std::string& wrapperPath, bool startup = false);
bool LoadWrapperSettings(const std::string& cfgPath, bool startup = false);
DWORD WINAPI KmmLiveReloadThread(LPVOID param);
