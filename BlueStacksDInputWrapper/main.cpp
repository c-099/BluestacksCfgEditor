#include "Source/Configuration.h"
#include "Source/WrapperRuntime.h"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        AppendStartupLogLine("DLL_PROCESS_ATTACH");
        gWrapperModuleHandle = hModule;
        InitializeCriticalSection(&gDesiredCfgLock);
        gDesiredCfgLockInitialized = true;
        InitializeCriticalSection(&gCustomCursorLock);
        gCustomCursorLockInitialized = true;
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, MainThread, hModule, 0, nullptr);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (lpReserved != nullptr) {
            RestoreEditorSavedCfgsOnProcessDetach();
        }
        if (gCustomCursorLockInitialized) {
            EnterCriticalSection(&gCustomCursorLock);
            DestroyCustomCursorsLocked();
            LeaveCriticalSection(&gCustomCursorLock);
            DeleteCriticalSection(&gCustomCursorLock);
            gCustomCursorLockInitialized = false;
        }
    }
    return TRUE;
}
