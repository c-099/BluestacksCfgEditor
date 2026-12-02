#include "WrapperPlatform.h"

// ========================================================================
// 1. DINPUT8 PROXY FORWARDER
// ========================================================================
typedef HRESULT(WINAPI *DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DirectInput8Create_t pOriginalDirectInput8Create = nullptr;

extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter) {
    // If we haven't loaded the real dinput8.dll yet, do it now
    if (!pOriginalDirectInput8Create) {
        char syspath[MAX_PATH] = {};
        if (GetSystemDirectoryA(syspath, MAX_PATH) == 0) {
            return E_FAIL;
        }
        strcat_s(syspath, "\\dinput8.dll"); // Points to C:\Windows\System32\dinput8.dll
        HMODULE hMod = LoadLibraryA(syspath);
        if (hMod) {
            pOriginalDirectInput8Create = (DirectInput8Create_t)GetProcAddress(hMod, "DirectInput8Create");
        }
    }
    // Forward the call to the real Windows DirectX file
    if (pOriginalDirectInput8Create) {
        return pOriginalDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
    }
    return E_FAIL;
}
