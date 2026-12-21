#include <windows.h>
#include <cstdio>

namespace {
HMODULE g_real_dinput8 = nullptr;

using DirectInput8Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
using DllCanUnloadNow_t    = HRESULT(WINAPI*)();
using DllGetClassObject_t  = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);
using DllReg_t             = HRESULT(WINAPI*)();

DirectInput8Create_t g_fn_DirectInput8Create = nullptr;
DllCanUnloadNow_t    g_fn_DllCanUnloadNow    = nullptr;
DllGetClassObject_t  g_fn_DllGetClassObject  = nullptr;
DllReg_t             g_fn_DllRegisterServer  = nullptr;
DllReg_t             g_fn_DllUnregisterServer = nullptr;

void ensure_real_loaded() {
    if (g_real_dinput8) return;
    char sys_dir[MAX_PATH] = {};
    GetSystemDirectoryA(sys_dir, MAX_PATH);
    char full_path[MAX_PATH] = {};
    snprintf(full_path, sizeof(full_path), "%s\\dinput8.dll", sys_dir);
    g_real_dinput8 = LoadLibraryA(full_path);
    if (g_real_dinput8) {
        g_fn_DirectInput8Create  = reinterpret_cast<DirectInput8Create_t>(GetProcAddress(g_real_dinput8, "DirectInput8Create"));
        g_fn_DllCanUnloadNow     = reinterpret_cast<DllCanUnloadNow_t>(GetProcAddress(g_real_dinput8, "DllCanUnloadNow"));
        g_fn_DllGetClassObject   = reinterpret_cast<DllGetClassObject_t>(GetProcAddress(g_real_dinput8, "DllGetClassObject"));
        g_fn_DllRegisterServer   = reinterpret_cast<DllReg_t>(GetProcAddress(g_real_dinput8, "DllRegisterServer"));
        g_fn_DllUnregisterServer = reinterpret_cast<DllReg_t>(GetProcAddress(g_real_dinput8, "DllUnregisterServer"));
    }
}
} // namespace

extern "C" {

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter) {
    ensure_real_loaded();
    if (!g_fn_DirectInput8Create) return E_FAIL;
    return g_fn_DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

HRESULT WINAPI Proxy_DllCanUnloadNow() {
    ensure_real_loaded();
    return g_fn_DllCanUnloadNow ? g_fn_DllCanUnloadNow() : S_FALSE;
}

HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    ensure_real_loaded();
    return g_fn_DllGetClassObject ? g_fn_DllGetClassObject(rclsid, riid, ppv) : CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI Proxy_DllRegisterServer() {
    ensure_real_loaded();
    return g_fn_DllRegisterServer ? g_fn_DllRegisterServer() : E_FAIL;
}

HRESULT WINAPI Proxy_DllUnregisterServer() {
    ensure_real_loaded();
    return g_fn_DllUnregisterServer ? g_fn_DllUnregisterServer() : E_FAIL;
}

} // extern "C"
