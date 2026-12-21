#include "../common/log.h"
#include "engine_hooks.h"
#include "lockstep.h"
#include "overlay.h"

#include <windows.h>
#include <thread>
#include <atomic>
#include <cstdlib>
#include <cstring>

namespace {

std::atomic<bool> g_running{false};
std::thread g_init_thread;

int detect_slot() {
    char env_buf[32] = {};
    if (GetEnvironmentVariableA("GTMF_COOP_SLOT", env_buf, sizeof(env_buf)) > 0) {
        return atoi(env_buf);
    }
    return GetPrivateProfileIntA("coop", "slot", 0, ".\\gtmf_coop.ini");
}

void bootstrap_worker() {
    int slot = detect_slot();
    gtmf::log::init("mod", slot);
    LOG_INFO("GTMF Co-op Mod loaded (PID=%lu, slot=%d)", GetCurrentProcessId(), slot);

    // Wait up to 20s for GRAVITECH3 codelibs to finish loading (tacgame, opgame, OR qbattle!)
    // Fast 5ms polling ensures hooks install ~100ms BEFORE i_window creates the HWND & D3D11 depth buffer!
    for (int i = 0; i < 4000 && g_running.load(); ++i) {
        if (GetModuleHandleA("base_main.codelib") &&
            (GetModuleHandleA("adv_interf.codelib") ||
             GetModuleHandleA("adv_opgame.codelib") ||
             GetModuleHandleA("adv_qbattle.codelib"))) {
            break;
        }
        Sleep(5);
    }
    if (!g_running.load()) return;

    bool is_tacgame = (GetModuleHandleA("adv_interf.codelib") != nullptr);
    // Start IPC client first so bridge_connected is already true before ThreadPoolInit / SetBattleSeed
    gtmf::coop::LockstepManager::instance().init(slot, is_tacgame);
    // If launched in Co-op (GTMF_COOP_SLOT set or bridge pipe already listening), wait cleanly
    // for IpcClient to attach before installing hooks & applying determinism patches!
    {
        char env_slot[32] = {};
        bool coop_env = (GetEnvironmentVariableA("GTMF_COOP_SLOT", env_slot, sizeof(env_slot)) > 0);
        char pipe_name[128];
        snprintf(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\gtmf_coop_%d", slot);
        int max_wait_iters = coop_env ? 200 : ((WaitNamedPipeA(pipe_name, 0) || GetLastError() == ERROR_SEM_TIMEOUT) ? 40 : 0);
        for (int w = 0; w < max_wait_iters && !gtmf::coop::LockstepManager::instance().get_hud_snapshot().bridge_connected; ++w) {
            Sleep(15);
        }
    }
    gtmf::engine::install_all_hooks(is_tacgame);
    gtmf::overlay::ensure_hwnd_tracked_early();

    // Hook basic_render.codelib pre-Present helper (zero dxgi.dll vtable mutation!)
    for (int i = 0; i < 200 && g_running.load(); ++i) {
        gtmf::engine::ensure_late_module_hooks();
        gtmf::overlay::ensure_hwnd_tracked_early();
        if (GetModuleHandleA("basic_render.codelib")) {
            gtmf::overlay::init();
            break;
        }
        Sleep(25);
    }

    while (g_running.load()) {
        gtmf::engine::ensure_late_module_hooks();
        gtmf::overlay::ensure_hwnd_tracked_early();
        gtmf::engine::poll_background_actions();
        Sleep(50);
    }
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);

        // Only activate inside starter_x64.exe (safety guard if anything else loads dinput8.dll)
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        if (strstr(exe, "starter_x64") != nullptr || strstr(exe, "STARTER_X64") != nullptr) {
            g_running.store(true);
            g_init_thread = std::thread(bootstrap_worker);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        g_running.store(false);
        if (g_init_thread.joinable()) g_init_thread.detach();
        gtmf::coop::LockstepManager::instance().shutdown();
        gtmf::overlay::shutdown();
        gtmf::engine::remove_all_hooks();
        gtmf::log::shutdown();
    }
    return TRUE;
}
