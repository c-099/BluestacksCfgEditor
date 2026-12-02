#pragma once

#include "WrapperPlatform.h"

typedef HCURSOR(WINAPI *SetCursorFn)(HCURSOR);

typedef void(__fastcall *BlueStacksApplyCursorFn)(void*);

inline constexpr uintptr_t kBlueStacksApplyCursorRva = 0x104050;

using BlueStacksMouseInputFn = char (__fastcall*)(HWND, unsigned int, const void*, int);

bool SafeCopyMemory(const void* source, void* destination, size_t length);

template <typename T>
bool SafeReadValue(const void* source, T* value) {
    return SafeCopyMemory(source, value, sizeof(T));
}

extern SetCursorFn pOriginalSetCursor;
extern BlueStacksApplyCursorFn pOriginalBlueStacksApplyCursor;

extern HMODULE gHdPlayerModuleBase;
extern bool gDebugConsoleEnabled;
extern std::atomic<bool> gSuppressEmulatorMouseWheel;
extern BlueStacksMouseInputFn pOriginalBlueStacksMouseInput;
char __fastcall CustomBlueStacksMouseInput(HWND window, unsigned int eventType, const void* position, int delta);
extern bool gCustomCursorEnabled;

extern std::string gCustomCursorMousePath;
extern std::string gCustomCursorMobaPath;
extern std::string gCustomCursorMobaRightPath;
extern std::string gCustomCursorBlankPath;

extern CRITICAL_SECTION gCustomCursorLock;
extern bool gCustomCursorLockInitialized;

extern HMODULE gWrapperModuleHandle;
void AppendStartupLogLine(const char* message);
double ClampDouble(double value, double minValue, double maxValue);
void DebugPrint(const char* format, ...);
void UpdateDebugConsoleVisibility();
void DestroyCustomCursorsLocked();
void ReloadCustomCursors();
void __fastcall CustomBlueStacksApplyCursor(void* styleStringObj);
HCURSOR WINAPI CustomSetCursor(HCURSOR cursor);
void ReportHookResolutionError(const char* targetName, const char* detail);

uintptr_t FindPattern(HMODULE hMod, const std::vector<int>& pattern);
uintptr_t ResolveFunction(HMODULE hMod, const std::vector<int>& pattern, uintptr_t fallbackRva);
bool IsRvaInsideModule(HMODULE hMod, uintptr_t rva);
FARPROC ResolveQtCoreExport(const char* procName);
bool GetFileWriteTime(const std::string& path, FILETIME* writeTime);
bool FileTimesDiffer(const FILETIME& left, const FILETIME& right);
std::string GetBlueStacksDataRoot();
std::string GetBrawlStarsLiveCfgPath();
std::string GetLiveUserFilesFolder();
std::string GetWrapperCfgPath();

bool IsReadableRange(const void* address, size_t length);

DWORD WINAPI MainThread(LPVOID lpReserved);
