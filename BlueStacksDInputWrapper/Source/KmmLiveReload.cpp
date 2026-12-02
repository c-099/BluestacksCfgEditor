#include "Configuration.h"
#include "WrapperRuntime.h"

bool LoadAndApplyPackageCfgSafely(
    KmmLoadPackageCfgFn loadPackageCfgFn,
    KmmSetActiveCfgFn setActiveCfgFn,
    KmmDestroyCfgFn destroyCfgFn,
    const std::string& packageName) {

    alignas(16) unsigned char cfgStorage[240] = {};
    bool cfgConstructed = false;

    __try {
        loadPackageCfgFn(cfgStorage, &packageName);
        cfgConstructed = true;

        __int64 applyResult = setActiveCfgFn(cfgStorage, 0);
        if (applyResult != 0) {
            DebugPrint(
                "KMM live reload: SetActiveCfg returned %lld for package=%s\n",
                static_cast<long long>(applyResult),
                packageName.c_str());
        }

        destroyCfgFn(cfgStorage);
        cfgConstructed = false;
        return applyResult == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("KMM live cfg apply failed", "The internal cfg load/apply path raised an exception for this reload request.");
        if (cfgConstructed) {
            __try {
                destroyCfgFn(cfgStorage);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                DebugPrint("KMM live reload: cfg cleanup after failed apply also raised an exception\n");
            }
        }

        return false;
    }
}

bool ReloadPackageCfg(HMODULE hdPlayerModule, const std::string& cfgPath, const std::string& packageName) {
    if (GetFileAttributesA(cfgPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        DebugPrint("KMM live reload: cfg file does not exist: %s\n", cfgPath.c_str());
        return false;
    }

    if (!IsRvaInsideModule(hdPlayerModule, kKmmLoadPackageCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmSetActiveCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmDestroyCfgRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmSetSchemeByNameRva) ||
        !IsRvaInsideModule(hdPlayerModule, kQtInvokeQVariantMethodRva) ||
        !IsRvaInsideModule(hdPlayerModule, kQVariantMetaTypeInterfaceRva) ||
        !IsRvaInsideModule(hdPlayerModule, kKmmGlobalStatePtrRva)) {
        ReportHookResolutionError("KMM live cfg apply", "One or more KMM reload or SetScheme/toast RVAs are outside the HD-Player image.");
        return false;
    }

    if (packageName.empty()) {
        DebugPrint("KMM live reload: package name is empty for %s\n", cfgPath.c_str());
        return false;
    }

    std::vector<int> setSchemeByNameSig = {
        0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x57, 0x41, 0x56, 0x48,
        0x83, 0xec, 0x40, 0x48, 0x8b, 0xd1, 0x48, 0x8d, 0x4c, 0x24,
        0x20, 0xff, 0x15, -1, -1, -1, -1, 0x48, 0x8b, 0x3d,
        -1, -1, -1, -1
    };
    std::vector<int> loadPackageCfgSig = {
        0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x74, 0x24, -1,
        0x57, 0x48, 0x81, 0xec, 0xd0, 0x02, 0x00, 0x00
    };
    std::vector<int> setActiveCfgSig = {
        0x48, 0x89, 0x5c, 0x24, -1, 0x48, 0x89, 0x6c, 0x24, -1,
        0x48, 0x89, 0x74, 0x24, -1, 0x57, 0x48, 0x81, 0xec, 0xe0,
        0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, -1, -1, -1, -1,
        0x48, 0x33, 0xc4, 0x48, 0x89, 0x84, 0x24, -1, -1, -1, -1,
        0x48, 0x8b, 0xf9
    };
    std::vector<int> destroyCfgSig = {
        0x40, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x91,
        0xd8, 0x00, 0x00, 0x00, 0x48, 0x8b, 0xf9, 0x48, 0x83,
        0xfa, 0x10, 0x72, -1, 0x48, 0x8b, 0x89, 0xc0, 0x00,
        0x00, 0x00, 0x48, 0xff, 0xc2, 0x48, 0x81, 0xfa, 0x00,
        0x10, 0x00, 0x00, 0x72, -1, 0x4c, 0x8b, 0x41, 0xf8,
        0x48, 0x83, 0xc2, 0x27, 0x49, 0x2b, 0xc8
    };

    uintptr_t loadPackageCfgAddr = ResolveFunction(hdPlayerModule, loadPackageCfgSig, kKmmLoadPackageCfgRva);
    if (!loadPackageCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "LoadPackageCfg signature resolution failed.");
        return false;
    }

    uintptr_t setActiveCfgAddr = ResolveFunction(hdPlayerModule, setActiveCfgSig, kKmmSetActiveCfgRva);
    if (!setActiveCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "SetActiveCfg signature resolution failed.");
        return false;
    }

    uintptr_t destroyCfgAddr = ResolveFunction(hdPlayerModule, destroyCfgSig, kKmmDestroyCfgRva);
    if (!destroyCfgAddr) {
        ReportHookResolutionError("KMM live cfg apply", "DestroyCfg signature resolution failed.");
        return false;
    }

    uintptr_t setSchemeByNameAddr = ResolveFunction(hdPlayerModule, setSchemeByNameSig, kKmmSetSchemeByNameRva);
    if (!setSchemeByNameAddr) {
        ReportHookResolutionError("KMM direct scheme switch", "SetScheme signature resolution failed.");
        return false;
    }

    LoadWrapperSettings(cfgPath);

    DebugPrint(
        "KMM live reload: loading and applying package cfg package=%s path=%s\n",
        packageName.c_str(),
        cfgPath.c_str());
    bool applied = LoadAndApplyPackageCfgSafely(
        reinterpret_cast<KmmLoadPackageCfgFn>(loadPackageCfgAddr),
        reinterpret_cast<KmmSetActiveCfgFn>(setActiveCfgAddr),
        reinterpret_cast<KmmDestroyCfgFn>(destroyCfgAddr),
        packageName);
    if (!applied) {
        return false;
    }

    std::string selectedSchemeName;
    if (!ExtractSelectedSchemeNameFromCfg(cfgPath, &selectedSchemeName)) {
        ReportHookResolutionError("KMM direct scheme switch", "The saved cfg did not contain a selected scheme name.");
        return false;
    }

    DebugPrint(
        "KMM live reload: directly selecting scheme package=%s scheme=%s path=%s\n",
        packageName.c_str(),
        selectedSchemeName.c_str(),
        cfgPath.c_str());
    auto setSchemeByNameFn = reinterpret_cast<KmmSetSchemeByNameFn>(setSchemeByNameAddr);
    return SetSelectedSchemeAndToastSafely(hdPlayerModule, setSchemeByNameFn, selectedSchemeName);
}

DWORD WINAPI KmmLiveReloadThread(LPVOID param) {
    const auto startup = *static_cast<const KmmLiveReloadStartup*>(param);
    HMODULE hdPlayerModule = startup.module;
    std::vector<ReloadMarkerState> knownReloadMarkers = DiscoverReloadMarkers();
    const std::string wrapperPath = GetWrapperCfgPath();
    FILETIME knownWrapperWriteTime = startup.wrapperWriteTime;
    bool hasKnownWrapperWriteTime = startup.hasLoadedWrapperWriteTime;

    DebugPrint("=== Live reload ===\n");
    DebugPrint("KMM live reload thread started for %s\n", GetLiveUserFilesFolder().c_str());
    DebugPrint("KMM live reload: watching all *.cfg.reload markers\n\n");

    while (true) {
        FILETIME wrapperWriteTime = {};
        const bool hasWrapperFile = GetFileWriteTime(wrapperPath, &wrapperWriteTime);
        if (!hasWrapperFile) {
            hasKnownWrapperWriteTime = false;
        } else if (!hasKnownWrapperWriteTime || FileTimesDiffer(knownWrapperWriteTime, wrapperWriteTime)) {
            if (LoadWrapperSettingsFromFile(wrapperPath)) {
                knownWrapperWriteTime = wrapperWriteTime;
                hasKnownWrapperWriteTime = true;
            }
        }

        std::vector<ReloadMarkerState> currentReloadMarkers = DiscoverReloadMarkers();
        for (const ReloadMarkerState& marker : currentReloadMarkers) {
            const ReloadMarkerState* knownMarker = FindReloadMarkerState(knownReloadMarkers, marker.reloadPath);
            bool editorRequestedReload = knownMarker == nullptr ||
                FileTimesDiffer(knownMarker->writeTime, marker.writeTime);
            if (!editorRequestedReload) {
                continue;
            }

            // Watch only explicit reload request markers, not cfg files.
            // BlueStacks can write cfg files as a side effect of scheme changes.
            RememberEditorSavedCfg(marker.cfgPath, marker.packageName);
            if (!hasWrapperFile) {
                LoadWrapperSettings(marker.cfgPath);
            }
            ReloadPackageCfg(hdPlayerModule, marker.cfgPath, marker.packageName);
            RestoreEditorSavedCfgs();
        }

        knownReloadMarkers = std::move(currentReloadMarkers);
        RestoreEditorSavedCfgs();
        Sleep(250);
    }
}
