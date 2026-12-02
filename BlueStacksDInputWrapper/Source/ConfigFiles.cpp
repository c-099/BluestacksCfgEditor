#include "Configuration.h"
#include "WrapperRuntime.h"

std::string GetBrawlStarsReloadRequestPath() {
    return GetBrawlStarsLiveCfgPath() + ".reload";
}

struct DesiredCfgState {
    std::string cfgPath;
    std::string packageName;
    std::string contents;
    ULONGLONG restoreUntilMs = 0;
};

CRITICAL_SECTION gDesiredCfgLock = {};
bool gDesiredCfgLockInitialized = false;
std::vector<DesiredCfgState> gDesiredCfgStates;

// BlueStacks re-writes the package cfg from its in-memory copy right after a reload
// (and while the scheme is being applied). The wrapper restores the editor-saved file
// when that happens, but only for a short window. Restoring for the whole session
// would keep overwriting configs the user later edited in the native BlueStacks
// controls editor, which made those edits invisible to the cfg editor.
constexpr ULONGLONG kEditorSavedCfgRestoreWindowMs = 15000;

std::string GetPackageNameFromCfgPath(const std::string& cfgPath) {
    size_t slashPos = cfgPath.find_last_of("\\/");
    size_t nameStart = slashPos == std::string::npos ? 0 : slashPos + 1;
    size_t cfgExtPos = cfgPath.rfind(".cfg");
    if (cfgExtPos == std::string::npos || cfgExtPos < nameStart) {
        return {};
    }

    return cfgPath.substr(nameStart, cfgExtPos - nameStart);
}

std::vector<ReloadMarkerState> DiscoverReloadMarkers() {
    std::vector<ReloadMarkerState> markers;
    std::string userFilesFolder = GetLiveUserFilesFolder();
    std::string searchPath = userFilesFolder + "\\*.cfg.reload";

    WIN32_FIND_DATAA findData = {};
    HANDLE findHandle = FindFirstFileA(searchPath.c_str(), &findData);
    if (findHandle == INVALID_HANDLE_VALUE) {
        return markers;
    }

    do {
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }

        std::string reloadPath = userFilesFolder + "\\" + findData.cFileName;
        std::string cfgPath = reloadPath;
        constexpr const char* reloadSuffix = ".reload";
        if (cfgPath.size() <= std::strlen(reloadSuffix)) {
            continue;
        }

        cfgPath.resize(cfgPath.size() - std::strlen(reloadSuffix));
        std::string packageName = GetPackageNameFromCfgPath(cfgPath);
        if (packageName.empty()) {
            continue;
        }

        ReloadMarkerState marker = {};
        marker.reloadPath = std::move(reloadPath);
        marker.cfgPath = std::move(cfgPath);
        marker.packageName = std::move(packageName);
        marker.writeTime = findData.ftLastWriteTime;
        markers.push_back(std::move(marker));
    } while (FindNextFileA(findHandle, &findData));

    FindClose(findHandle);
    return markers;
}

const ReloadMarkerState* FindReloadMarkerState(
    const std::vector<ReloadMarkerState>& markers,
    const std::string& reloadPath) {

    for (const ReloadMarkerState& marker : markers) {
        if (marker.reloadPath == reloadPath) {
            return &marker;
        }
    }

    return nullptr;
}

bool ReadWholeFile(const std::string& path, std::string* contents) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    contents->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !contents->empty();
}

bool WriteWholeFileAtomically(const std::string& path, const std::string& contents) {
    size_t slashPos = path.find_last_of("\\/");
    std::string folder = slashPos == std::string::npos ? "." : path.substr(0, slashPos);
    std::string fileName = slashPos == std::string::npos ? path : path.substr(slashPos + 1);

    std::string tempPath = folder + "\\" + fileName +
        ".restore." +
        std::to_string(GetCurrentProcessId()) +
        "." +
        std::to_string(GetCurrentThreadId()) +
        "." +
        std::to_string(GetTickCount()) +
        ".tmp";

    HANDLE file = CreateFileA(
        tempPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DebugPrint("KMM live reload: failed to create temp restore file %s error=%lu\n", tempPath.c_str(), GetLastError());
        return false;
    }

    bool ok = true;
    const char* data = contents.data();
    size_t remaining = contents.size();
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written != chunk) {
            DebugPrint("KMM live reload: failed to write temp restore file %s error=%lu\n", tempPath.c_str(), GetLastError());
            ok = false;
            break;
        }

        data += written;
        remaining -= written;
    }

    if (ok) {
        FlushFileBuffers(file);
    }

    CloseHandle(file);

    if (!ok) {
        DeleteFileA(tempPath.c_str());
        return false;
    }

    if (!MoveFileExA(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
        DebugPrint("KMM live reload: failed to replace cfg %s from %s error=%lu\n", path.c_str(), tempPath.c_str(), GetLastError());
        DeleteFileA(tempPath.c_str());
        return false;
    }

    return true;
}

void RememberEditorSavedCfg(const std::string& cfgPath, const std::string& packageName) {
    if (!gDesiredCfgLockInitialized) return;

    std::string contents;
    if (!ReadWholeFile(cfgPath, &contents)) {
        DebugPrint("KMM live reload: could not cache editor-saved cfg %s\n", cfgPath.c_str());
        return;
    }

    EnterCriticalSection(&gDesiredCfgLock);
    auto existing = std::find_if(
        gDesiredCfgStates.begin(),
        gDesiredCfgStates.end(),
        [&](const DesiredCfgState& state) {
            return state.cfgPath == cfgPath;
        });

    ULONGLONG restoreUntilMs = GetTickCount64() + kEditorSavedCfgRestoreWindowMs;
    if (existing == gDesiredCfgStates.end()) {
        gDesiredCfgStates.push_back(DesiredCfgState{ cfgPath, packageName, std::move(contents), restoreUntilMs });
    } else {
        existing->packageName = packageName;
        existing->contents = std::move(contents);
        existing->restoreUntilMs = restoreUntilMs;
    }

    LeaveCriticalSection(&gDesiredCfgLock);
    DebugPrint("KMM live reload: cached editor-saved cfg package=%s path=%s\n", packageName.c_str(), cfgPath.c_str());
}

void RestoreEditorSavedCfgsSnapshot(const std::vector<DesiredCfgState>& snapshot) {
    for (const DesiredCfgState& state : snapshot) {
        std::string currentContents;
        bool currentRead = ReadWholeFile(state.cfgPath, &currentContents);
        if (currentRead && currentContents == state.contents) {
            continue;
        }

        if (WriteWholeFileAtomically(state.cfgPath, state.contents)) {
            DebugPrint(
                "KMM live reload: restored editor-saved cfg package=%s path=%s\n",
                state.packageName.c_str(),
                state.cfgPath.c_str());
        }
    }
}

void RestoreEditorSavedCfgs() {
    if (!gDesiredCfgLockInitialized) return;

    std::vector<DesiredCfgState> snapshot;
    std::vector<std::string> expiredPaths;
    ULONGLONG now = GetTickCount64();

    EnterCriticalSection(&gDesiredCfgLock);
    for (auto it = gDesiredCfgStates.begin(); it != gDesiredCfgStates.end();) {
        if (now < it->restoreUntilMs) {
            snapshot.push_back(*it);
            ++it;
            continue;
        }

        expiredPaths.push_back(it->cfgPath);
        it = gDesiredCfgStates.erase(it);
    }
    LeaveCriticalSection(&gDesiredCfgLock);

    for (const std::string& expiredPath : expiredPaths) {
        DebugPrint("KMM live reload: dropped editor-saved cfg snapshot after restore window %s\n", expiredPath.c_str());
    }

    RestoreEditorSavedCfgsSnapshot(snapshot);
}

void RestoreEditorSavedCfgsOnProcessDetach() {
    // Detach uses the same expiring snapshots so an old editor snapshot cannot
    // overwrite config changes made later in the native BlueStacks controls editor.
    RestoreEditorSavedCfgs();
}

uintptr_t ModuleAddressFromRva(HMODULE hMod, uintptr_t rva) {
    if (!IsRvaInsideModule(hMod, rva)) return 0;
    return reinterpret_cast<uintptr_t>(hMod) + rva;
}

bool IsJsonWhitespace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t SkipJsonWhitespace(const std::string& json, size_t pos, size_t end) {
    while (pos < end && IsJsonWhitespace(json[pos])) {
        ++pos;
    }
    return pos;
}

int HexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool ParseJsonStringAt(const std::string& json, size_t quotePos, size_t end, std::string* value, size_t* nextPos) {
    if (quotePos >= end || json[quotePos] != '"') return false;

    std::string parsed;
    for (size_t pos = quotePos + 1; pos < end; ++pos) {
        char c = json[pos];
        if (c == '"') {
            *value = std::move(parsed);
            *nextPos = pos + 1;
            return true;
        }

        if (c != '\\') {
            parsed.push_back(c);
            continue;
        }

        if (++pos >= end) return false;
        char escaped = json[pos];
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
            if (pos + 4 >= end) return false;
            {
                int value16 = 0;
                for (int i = 0; i < 4; ++i) {
                    int digit = HexDigitValue(json[pos + 1 + i]);
                    if (digit < 0) return false;
                    value16 = (value16 << 4) | digit;
                }
                pos += 4;
                parsed.push_back(value16 >= 0 && value16 <= 0x7F ? static_cast<char>(value16) : '?');
            }
            break;
        default:
            parsed.push_back(escaped);
            break;
        }
    }

    return false;
}

size_t FindMatchingJsonToken(const std::string& json, size_t openPos, size_t end, char openToken, char closeToken) {
    if (openPos >= end || json[openPos] != openToken) return std::string::npos;

    std::vector<char> expectedClosers;
    expectedClosers.push_back(closeToken);
    for (size_t pos = openPos; pos < end; ++pos) {
        char c = json[pos];
        if (c == '"') {
            std::string ignored;
            size_t afterString = pos;
            if (!ParseJsonStringAt(json, pos, end, &ignored, &afterString)) {
                return std::string::npos;
            }
            pos = afterString - 1;
            continue;
        }

        if (pos != openPos && (c == '{' || c == '[')) {
            expectedClosers.push_back(c == '{' ? '}' : ']');
        } else if (c == '}' || c == ']') {
            if (expectedClosers.empty() || expectedClosers.back() != c) {
                return std::string::npos;
            }

            expectedClosers.pop_back();
            if (expectedClosers.empty()) {
                return pos;
            }
        }
    }

    return std::string::npos;
}

bool FindTopLevelJsonKeyValueStart(
    const std::string& json,
    size_t objectStart,
    size_t objectEnd,
    const char* key,
    size_t* valueStart) {

    if (objectStart >= objectEnd || json[objectStart] != '{') return false;

    int depth = 1;
    for (size_t pos = objectStart + 1; pos < objectEnd; ++pos) {
        char c = json[pos];
        if (c == '"') {
            std::string parsedKey;
            size_t afterString = pos;
            if (!ParseJsonStringAt(json, pos, objectEnd, &parsedKey, &afterString)) {
                return false;
            }

            if (depth == 1 && parsedKey == key) {
                size_t colonPos = SkipJsonWhitespace(json, afterString, objectEnd);
                if (colonPos < objectEnd && json[colonPos] == ':') {
                    *valueStart = SkipJsonWhitespace(json, colonPos + 1, objectEnd);
                    return true;
                }
            }

            pos = afterString - 1;
            continue;
        }

        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
            if (depth <= 0) break;
        }
    }

    return false;
}

bool ParseJsonBoolAt(const std::string& json, size_t pos, size_t end, bool* value) {
    if (pos + 4 <= end && json.compare(pos, 4, "true") == 0) {
        *value = true;
        return true;
    }
    if (pos + 5 <= end && json.compare(pos, 5, "false") == 0) {
        *value = false;
        return true;
    }
    return false;
}

bool ExtractSelectedSchemeNameFromCfg(const std::string& cfgPath, std::string* schemeName) {
    std::string json;
    if (!ReadWholeFile(cfgPath, &json)) {
        DebugPrint("KMM live reload: failed to read cfg for selected scheme: %s\n", cfgPath.c_str());
        return false;
    }

    size_t controlSchemesKey = json.find("\"ControlSchemes\"");
    if (controlSchemesKey == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes key not found in %s\n", cfgPath.c_str());
        return false;
    }

    size_t arrayStart = json.find('[', controlSchemesKey);
    if (arrayStart == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes array not found in %s\n", cfgPath.c_str());
        return false;
    }

    size_t arrayEnd = FindMatchingJsonToken(json, arrayStart, json.size(), '[', ']');
    if (arrayEnd == std::string::npos) {
        DebugPrint("KMM live reload: ControlSchemes array is malformed in %s\n", cfgPath.c_str());
        return false;
    }

    for (size_t pos = arrayStart + 1; pos < arrayEnd;) {
        pos = SkipJsonWhitespace(json, pos, arrayEnd);
        if (pos >= arrayEnd) break;
        if (json[pos] == ',') {
            ++pos;
            continue;
        }
        if (json[pos] != '{') {
            ++pos;
            continue;
        }

        size_t objectEnd = FindMatchingJsonToken(json, pos, arrayEnd + 1, '{', '}');
        if (objectEnd == std::string::npos) {
            DebugPrint("KMM live reload: scheme object is malformed in %s\n", cfgPath.c_str());
            return false;
        }

        size_t selectedValuePos = 0;
        bool selected = false;
        if (FindTopLevelJsonKeyValueStart(json, pos, objectEnd, "Selected", &selectedValuePos) &&
            ParseJsonBoolAt(json, selectedValuePos, objectEnd, &selected) &&
            selected) {

            size_t nameValuePos = 0;
            size_t afterName = 0;
            std::string parsedName;
            if (FindTopLevelJsonKeyValueStart(json, pos, objectEnd, "Name", &nameValuePos) &&
                ParseJsonStringAt(json, nameValuePos, objectEnd, &parsedName, &afterName) &&
                !parsedName.empty()) {

                *schemeName = std::move(parsedName);
                return true;
            }
        }

        pos = objectEnd + 1;
    }

    DebugPrint("KMM live reload: no selected scheme found in %s\n", cfgPath.c_str());
    return false;
}

bool ShowSchemeChangedToastUnsafe(HMODULE hdPlayerModule, const std::string& schemeName) {
    uintptr_t base = reinterpret_cast<uintptr_t>(hdPlayerModule);
    uintptr_t globalStatePtrAddress = ModuleAddressFromRva(hdPlayerModule, kKmmGlobalStatePtrRva);
    if (!globalStatePtrAddress) return false;

    uintptr_t kmmState = *reinterpret_cast<uintptr_t*>(globalStatePtrAddress);
    if (!kmmState) {
        DebugPrint("KMM live reload: g_kmm_state is null; toast skipped\n");
        return false;
    }

    uintptr_t qmlObject = *reinterpret_cast<uintptr_t*>(kmmState);
    if (!qmlObject) {
        DebugPrint("KMM live reload: KMM QML object is null; toast skipped\n");
        return false;
    }

    std::vector<int> qtInvokeQVariantMethodSig = {
        0x4c, 0x8b, 0xdc, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00, 0x00,
        0x41, 0x0f, 0x10, 0x00, 0x33, 0xc0, 0x41, 0xb9, 0x02, 0x00,
        0x00, 0x00, 0xf2, 0x41, 0x0f, 0x10, 0x48, 0x10
    };
    uintptr_t invokeMethodAddr = ResolveFunction(
        hdPlayerModule,
        qtInvokeQVariantMethodSig,
        kQtInvokeQVariantMethodRva);
    if (!invokeMethodAddr) {
        DebugPrint("KMM live reload: Qt QVariant invoke helper signature resolution failed; toast skipped\n");
        return false;
    }

    auto qStringFromStdString = reinterpret_cast<QStringFromStdStringFn>(
        ResolveQtCoreExport(kQStringFromStdStringSymbol));
    auto qStringDtor = reinterpret_cast<QStringDtorFn>(
        ResolveQtCoreExport(kQStringDtorSymbol));
    auto qVariantFromQString = reinterpret_cast<QVariantFromQStringFn>(
        ResolveQtCoreExport(kQVariantFromQStringSymbol));
    auto qVariantDtor = reinterpret_cast<QVariantDtorFn>(
        ResolveQtCoreExport(kQVariantDtorSymbol));
    auto invokeMethod = reinterpret_cast<QtInvokeQVariantMethodFn>(invokeMethodAddr);
    if (!qStringFromStdString || !qStringDtor || !qVariantFromQString || !qVariantDtor) {
        DebugPrint("KMM live reload: QtCore QString/QVariant exports could not be resolved; toast skipped\n");
        return false;
    }

    alignas(16) unsigned char qStringStorage[64] = {};
    alignas(16) unsigned char qVariantStorage[64] = {};
    bool qStringConstructed = false;
    bool qVariantConstructed = false;

    qStringFromStdString(qStringStorage, &schemeName);
    qStringConstructed = true;
    qVariantFromQString(qVariantStorage, qStringStorage);
    qVariantConstructed = true;

    QtQVariantInvokeArg arg = {
        reinterpret_cast<void*>(base + kQVariantMetaTypeInterfaceRva),
        "QVariant",
        qVariantStorage
    };

    invokeMethod(qmlObject, "fShowSchemeChangedToast", &arg);

    if (qVariantConstructed) {
        qVariantDtor(qVariantStorage);
    }
    if (qStringConstructed) {
        qStringDtor(qStringStorage);
    }

    return true;
}

bool SetSelectedSchemeAndToastSafely(
    HMODULE hdPlayerModule,
    KmmSetSchemeByNameFn setSchemeByNameFn,
    const std::string& schemeName) {

    __try {
        setSchemeByNameFn(&schemeName);
        ShowSchemeChangedToastUnsafe(hdPlayerModule, schemeName);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ReportHookResolutionError("KMM direct scheme switch failed", "The internal SetScheme/toast path raised an exception for this reload request.");
        return false;
    }
}
