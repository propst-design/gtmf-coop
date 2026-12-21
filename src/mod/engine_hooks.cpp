#include "engine_hooks.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>
#include <cstring>
#include <atomic>
#include <string>
#include <thread>

namespace gtmf::engine {

namespace {

// Match exact layout of TrackState at base_main + 0x4CFA0 (from dumpbin)
#pragma pack(push, 1)
struct TickSlice {
    uint32_t phys_ms;
    float    visual_dt;
    uint32_t flags;
};
#pragma pack(pop)

// Module bases
uintptr_t g_base_shell  = 0;
uintptr_t g_base_main   = 0;
uintptr_t g_adv_interf  = 0;
uintptr_t g_adv_game    = 0;

// In-memory patches that replace raw ASLR heap-pointer hashes in adv_physic.codelib
// with deterministic i_object creation ID ([obj+0x70]) so Host & Client compute identical
// unit angle jitter and infantry/vehicle pseudo-random behavior!
struct CodePatch {
    uintptr_t            rva;
    size_t               len;
    uint8_t              expected[16];
    uint8_t              patched[16];
    uint8_t              saved[16];
    bool                 applied;
    const char*          label;
};

CodePatch g_physic_ptrhash_patches[] = {
    { // adv_physic+0x031F63: vehicle & human target-dir angle jitter (shr rcx,4 -> mov ecx,[rcx+0x70])
        0x031F63, 11,
        { 0x48,0xC1,0xE9,0x04, 0x44,0x69,0xC1,0xB1,0x79,0x37,0x9E },
        { 0x8B,0x49,0x70,      0x44,0x69,0xC1,0xB1,0x79,0x37,0x9E, 0x90 },
        {}, false, "adv_physic+0x031F63 (unit angle jitter)"
    },
    { // adv_physic+0x110A4B: human AI hash (mov rax,rbx; xorps; shr rax,4 -> mov eax,[rbx+0x70])
        0x110A4B, 16,
        { 0x48,0x8B,0xC3, 0x0F,0x57,0xC0, 0x48,0xC1,0xE8,0x04, 0x69,0xC8,0xB1,0x79,0x37,0x9E },
        { 0x8B,0x43,0x70, 0x0F,0x57,0xC0, 0x69,0xC8,0xB1,0x79,0x37,0x9E, 0x90,0x90,0x90,0x90 },
        {}, false, "adv_physic+0x110A4B (human hash #1)"
    },
    { // adv_physic+0x1114B9: human AI hash (mov rax,r9; shr rax,4 -> mov eax,[r9+0x70])
        0x1114B9, 13,
        { 0x49,0x8B,0xC1, 0x48,0xC1,0xE8,0x04, 0x69,0xD0,0xB1,0x79,0x37,0x9E },
        { 0x41,0x8B,0x41,0x70, 0x69,0xD0,0xB1,0x79,0x37,0x9E, 0x90,0x90,0x90 },
        {}, false, "adv_physic+0x1114B9 (human hash #2)"
    },
    { // adv_physic+0x0CE3CB: human/unit low-32 ptr hash (imul eax,edi -> imul eax,[rdi+0x70])
        0x0CE3CB, 14,
        { 0x69,0xC7,0xB1,0x79,0x37,0x9E, 0x33,0xC8, 0x81,0xF1,0xAB,0xC3,0xE2,0x52 },
        { 0x69,0x47,0x70,0xB1,0x79,0x37,0x9E, 0x35,0xAB,0xC3,0xE2,0x52, 0x33,0xC8 },
        {}, false, "adv_physic+0x0CE3CB (unit hash #3)"
    },
    { // adv_physic+0x0E7F39: human/unit low-32 ptr hash (imul ecx,ebx -> imul eax,[rbx+0x70])
        0x0E7F39, 14,
        { 0x69,0xCB,0xB1,0x79,0x37,0x9E, 0x81,0xF1,0xDE,0x22,0x1D,0xB5, 0x8B,0xC1 },
        { 0x69,0x43,0x70,0xB1,0x79,0x37,0x9E, 0x35,0xDE,0x22,0x1D,0xB5, 0x8B,0xC8 },
        {}, false, "adv_physic+0x0E7F39 (unit hash #4)"
    },
};

uintptr_t g_adv_physic = 0;

void apply_physic_ptrhash_patches(uintptr_t base) {
    if (!base) return;
    g_adv_physic = base;
    for (auto& p : g_physic_ptrhash_patches) {
        uint8_t* dst = reinterpret_cast<uint8_t*>(base + p.rva);
        if (memcmp(dst, p.expected, p.len) != 0) {
            LOG_WARN("Skipped code patch %s (byte mismatch)", p.label);
            continue;
        }
        memcpy(p.saved, dst, p.len);
        DWORD old_prot = 0;
        if (VirtualProtect(dst, p.len, PAGE_EXECUTE_READWRITE, &old_prot)) {
            memcpy(dst, p.patched, p.len);
            DWORD dummy = 0;
            VirtualProtect(dst, p.len, old_prot, &dummy);
            FlushInstructionCache(GetCurrentProcess(), dst, p.len);
            p.applied = true;
            LOG_INFO("Applied deterministic object-ID patch: %s", p.label);
        }
    }
}

void remove_physic_ptrhash_patches() {
    if (!g_adv_physic) return;
    for (auto& p : g_physic_ptrhash_patches) {
        if (!p.applied) continue;
        uint8_t* dst = reinterpret_cast<uint8_t*>(g_adv_physic + p.rva);
        DWORD old_prot = 0;
        if (VirtualProtect(dst, p.len, PAGE_EXECUTE_READWRITE, &old_prot)) {
            memcpy(dst, p.saved, p.len);
            DWORD dummy = 0;
            VirtualProtect(dst, p.len, old_prot, &dummy);
            FlushInstructionCache(GetCurrentProcess(), dst, p.len);
            p.applied = false;
        }
    }
}

// Inline hooks
hook::InlineHook g_hk_threadpool_init;
hook::InlineHook g_hk_set_seed;
hook::InlineHook g_hk_ctrltimer_tick;
hook::InlineHook g_hk_read_track_frame;
hook::InlineHook g_hk_issue_order;
hook::InlineHook g_hk_issue_bg_order;
hook::InlineHook g_hk_end_placement;
hook::InlineHook g_hk_start_battle;
hook::InlineHook g_hk_interf_update;
hook::InlineHook g_hk_animch_update;

HANDLE g_tacplc_mutex = nullptr;
struct ScopedTacPlcLock {
    ScopedTacPlcLock() {
        if (!g_tacplc_mutex) g_tacplc_mutex = CreateMutexA(nullptr, FALSE, "Local\\GTMF_Coop_TacPlc_Lock");
        if (g_tacplc_mutex) WaitForSingleObject(g_tacplc_mutex, 5000);
    }
    ~ScopedTacPlcLock() {
        if (g_tacplc_mutex) ReleaseMutex(g_tacplc_mutex);
    }
};

// Live engine singleton pointers
void* g_objman       = nullptr;
void* g_ctrltimer    = nullptr;
void* g_intereff     = nullptr;
void* g_path_manager = nullptr;
void* g_animch       = nullptr;

// Lockstep barrier for adv_game's background Path thread (exactly 1 deterministic pass per turn!)
std::atomic<DWORD>    g_path_thread_id{0};
std::atomic<bool>     g_path_lockstep_barrier{false};
std::atomic<int64_t>  g_path_fake_qpc{100000000LL};
std::atomic<uint32_t> g_path_pass_count{0};
HANDLE                g_path_go_ev   = nullptr;
HANDLE                g_path_done_ev = nullptr;

// Vtable originals
using ObjmanSimTickMark_t  = uint32_t(__fastcall*)(void* objman, uint8_t is_begin, double sim_time);
using ObjmanDt1Log_t       = void(__fastcall*)(void* objman, const char* msg);
using CtrltimerSetSpeed_t  = void(__fastcall*)(void* ct, float speed);
using CtrltimerSetPaused_t = void(__fastcall*)(void* ct, uint8_t paused);
using CtrltimerGetMode_t   = int(__fastcall*)(void* ct);
using CtrltimerRecordEv_t  = void(__fastcall*)(void* ct, const void* data, uint32_t size);
using TacticsIssueOrder_t  = int(__fastcall*)(void* tac, void* ord, void* units, void* mods, uint8_t f1, int f2);

ObjmanSimTickMark_t  g_orig_sim_tick_mark  = nullptr;
ObjmanDt1Log_t       g_orig_dt1_log        = nullptr;
CtrltimerSetSpeed_t  g_orig_set_speed      = nullptr;
CtrltimerSetPaused_t g_orig_set_paused     = nullptr;
CtrltimerGetMode_t   g_orig_get_mode       = nullptr;
CtrltimerRecordEv_t  g_orig_record_event   = nullptr;
TacticsIssueOrder_t  g_orig_tactics_issue  = nullptr;

// Direct engine function typedefs
using ThreadPoolInit_t = void(__fastcall*)(void* pool, uint32_t num_threads);
using SetBattleSeed_t  = void(__fastcall*)(void* objman, uint32_t seed);
using GetTrackState_t  = uint8_t*(__fastcall*)();
using CtrltimerTick_t  = void(__fastcall*)(void* ct, float real_dt, uint32_t arg3);
using ReadTrackFrame_t = uint8_t(__fastcall*)(uint8_t* ts, void* timer);
using IssueOrder_t     = int(__fastcall*)(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2);
using IssueBgOrder_t   = void(__fastcall*)(void* intereff);
using SerializeOrder_t = void(__fastcall*)(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2);
using ReplayEvent_t    = void(__fastcall*)(void* intereff, const void* data, uint32_t size);
using SerializePhase_t = void(__fastcall*)(void* intereff, uint8_t is_end_placement);
using PhaseFn_t        = uint8_t(__fastcall*)(void* intereff);
using InterfUpdate_t   = void(__fastcall*)(void* intereff, float dt);
using AnimchUpdate_t   = void(__fastcall*)(void* animch, float dt);

// Thread-local capture/replay guards (sim runs on main thread)
thread_local bool     tl_capturing_order   = false;
thread_local bool     tl_capturing_phase   = false;
thread_local bool     tl_phase_is_end_plc  = false;
thread_local bool     tl_bg_capture_mode   = false;
thread_local bool     tl_in_lockstep_tick  = false;
thread_local uint32_t tl_last_dt1_hash     = 0;
thread_local bool     tl_got_dt1_hash      = false;
thread_local bool     tl_has_pending_turn  = false;
thread_local bool     tl_frame_had_turn    = false;
coop::CommittedTurn   g_pending_turn;
TickSlice             g_active_slice{};
std::atomic<bool>     g_outer_lockstep_armed{false};

std::atomic<bool> g_objman_vt_hooked{false};
std::atomic<bool> g_ct_vt_hooked{false};
std::atomic<bool> g_tac_vt_hooked{false};
std::atomic<uint32_t> g_sim_time_ms{0};
std::atomic<uint16_t> g_last_ui_speed{100};

// IAT hook for base_shell!CreateProcessA (to sync tacgame_image.cfgpack on opgame -> tacgame)
using CreateProcessA_t = BOOL(WINAPI*)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
                                       BOOL, DWORD, LPVOID, LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);
CreateProcessA_t g_orig_CreateProcessA = nullptr;
std::string g_last_tac_cmdline;

// IAT hook for base_main!GetForegroundWindow (keeps sim ticking when unfocused/alt-tabbed in Co-op!)
using GetForegroundWindow_t = HWND(WINAPI*)();
GetForegroundWindow_t g_orig_GetForegroundWindow = nullptr;
std::atomic<HWND> g_game_hwnd{nullptr};

HWND WINAPI Detour_MainGetForegroundWindow() {
    HWND h = g_game_hwnd.load();
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (h && snap.bridge_connected) {
        return h;
    }
    return g_orig_GetForegroundWindow ? g_orig_GetForegroundWindow() : GetForegroundWindow();
}

// IAT hook for adv_game!QueryPerformanceCounter:
// adv_game.codelib uses QPC wall-clock budgets (e.g. 4.0ms time-slicer in i_divisions @ 0x11E152
// and grid/vis updates @ 0x1622BB / 0x1630A9) to break out of unit update loops early on CPU jitter.
// Returning deterministic sim-time QPC while lockstep is armed ensures both peers process the exact
// same set of units on every lockstep turn regardless of CPU speed or scheduling!
using QueryPerformanceCounter_t = BOOL(WINAPI*)(LARGE_INTEGER*);
QueryPerformanceCounter_t g_orig_AdvGameQPC = nullptr;
QueryPerformanceCounter_t g_orig_AdvPhysicQPC = nullptr;
QueryPerformanceCounter_t g_orig_BasicGameQPC = nullptr;
QueryPerformanceCounter_t g_orig_BasicPhysicQPC = nullptr;
QueryPerformanceCounter_t g_orig_AdvInterfQPC = nullptr;
QueryPerformanceCounter_t g_orig_BaseMainQPC = nullptr;
std::atomic<uint32_t>     g_pipe_qpc_hits{0};

BOOL WINAPI Detour_DeterministicQPC(LARGE_INTEGER* out, QueryPerformanceCounter_t orig_fn) {
    if (g_outer_lockstep_armed.load() && out) {
        static LARGE_INTEGER s_freq = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f;
        }();
        LONGLONG sim_ms = 10000LL + static_cast<LONGLONG>(g_sim_time_ms.load());
        out->QuadPart = (sim_ms * s_freq.QuadPart) / 1000LL;
        return TRUE;
    }
    return orig_fn ? orig_fn(out) : QueryPerformanceCounter(out);
}

BOOL WINAPI Detour_AdvGameQPC(LARGE_INTEGER* out) {
    return Detour_DeterministicQPC(out, g_orig_AdvGameQPC);
}

BOOL WINAPI Detour_AdvPhysicQPC(LARGE_INTEGER* out) {
    return Detour_DeterministicQPC(out, g_orig_AdvPhysicQPC);
}

BOOL WINAPI Detour_BasicGameQPC(LARGE_INTEGER* out) {
    return Detour_DeterministicQPC(out, g_orig_BasicGameQPC);
}

BOOL WINAPI Detour_BasicPhysicQPC(LARGE_INTEGER* out) {
    return Detour_DeterministicQPC(out, g_orig_BasicPhysicQPC);
}

BOOL WINAPI Detour_AdvInterfQPC(LARGE_INTEGER* out) {
    return Detour_DeterministicQPC(out, g_orig_AdvInterfQPC);
}

// Disable base_main i_pipeline's 30ms real-time wall-clock time-slicer (0x13E00..0x14550)
// and i_ctrltimer's real-time elapsed ms recorder (0x09E00..0x0A400) once lockstep is active,
// while leaving base_main's outer i_timer frame clock and battle loading untouched!
BOOL WINAPI Detour_BaseMainQPC(LARGE_INTEGER* out) {
    if (g_outer_lockstep_armed.load() &&
        coop::LockstepManager::instance().is_lockstep_active() &&
        g_base_main && out) {
        uintptr_t rva = reinterpret_cast<uintptr_t>(_ReturnAddress()) - g_base_main;
        if ((rva >= 0x13E00 && rva < 0x14550) || (rva >= 0x09E00 && rva < 0x0A400)) {
            if (rva >= 0x13E00 && rva < 0x14550) {
                uint32_t h = g_pipe_qpc_hits.fetch_add(1);
                if (h == 0) {
                    LOG_INFO("Intercepted live base_main i_pipeline 30ms QPC time-slicer at +0x%llX!",
                             static_cast<unsigned long long>(rva));
                }
            }
            return Detour_DeterministicQPC(out, g_orig_BaseMainQPC);
        }
    }
    return g_orig_BaseMainQPC ? g_orig_BaseMainQPC(out) : QueryPerformanceCounter(out);
}

// Deterministic C-runtime rand() replacement for basic_game, adv_interf, and base_shell,
// seeded from the synced DT1 battle_seed so unhooked CRT rand() calls never diverge!
using CrtRand_t = int(__cdecl*)();
CrtRand_t g_orig_BasicGameRand = nullptr;
CrtRand_t g_orig_AdvInterfRand = nullptr;
CrtRand_t g_orig_BaseShellRand = nullptr;
std::atomic<uint32_t> g_det_rand_state{0x12345678u};

int __cdecl Detour_DeterministicRand(CrtRand_t orig_fn) {
    if (g_outer_lockstep_armed.load()) {
        uint32_t prev = g_det_rand_state.load();
        uint32_t next;
        do {
            next = prev * 214013u + 2531011u;
        } while (!g_det_rand_state.compare_exchange_weak(prev, next));
        return static_cast<int>((next >> 16) & 0x7FFFu);
    }
    return orig_fn ? orig_fn() : 0;
}

int __cdecl Detour_BasicGameRand() { return Detour_DeterministicRand(g_orig_BasicGameRand); }
int __cdecl Detour_AdvInterfRand() { return Detour_DeterministicRand(g_orig_AdvInterfRand); }
int __cdecl Detour_BaseShellRand() { return Detour_DeterministicRand(g_orig_BaseShellRand); }

// IAT hook for adv_physic!GetTickCount (eliminates 350ms wall-clock timeout race @ 0x93292)
using GetTickCount_t = DWORD(WINAPI*)();
GetTickCount_t g_orig_AdvPhysicGetTickCount = nullptr;

DWORD WINAPI Detour_AdvPhysicGetTickCount() {
    if (g_outer_lockstep_armed.load()) {
        return 10000u + g_sim_time_ms.load();
    }
    return g_orig_AdvPhysicGetTickCount ? g_orig_AdvPhysicGetTickCount() : GetTickCount();
}

// IAT hook for adv_game!_beginthreadex:
// Returning 0 for the AI map background worker (adv_game!0x116C70) triggers the engine's
// own built-in deterministic main-thread fallback ("AI map: ... computed in the main thread")!
using BeginThreadEx_t = uintptr_t(__cdecl*)(void*, unsigned, unsigned(__stdcall*)(void*), void*, unsigned, unsigned*);
BeginThreadEx_t g_orig_AdvGameBeginThreadEx = nullptr;

using Sleep_t = void(WINAPI*)(DWORD);
Sleep_t g_orig_AdvGameSleep = nullptr;

using MsvcpQpc_t = int64_t(__cdecl*)();
MsvcpQpc_t g_orig_AdvGameMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_AdvPhysicMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_BasicGameMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_AdvInterfMsvcpQpc = nullptr;

int64_t __cdecl Detour_DeterministicMsvcpQpc(MsvcpQpc_t orig_fn) {
    if (g_path_lockstep_barrier.load() && GetCurrentThreadId() == g_path_thread_id.load()) {
        return g_path_fake_qpc.load();
    }
    if (g_outer_lockstep_armed.load()) {
        static int64_t s_freq = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return static_cast<int64_t>(f.QuadPart);
        }();
        int64_t sim_ms = 10000LL + static_cast<int64_t>(g_sim_time_ms.load());
        return (sim_ms * s_freq) / 1000LL;
    }
    return orig_fn ? orig_fn() : 0;
}

int64_t __cdecl Detour_AdvGameMsvcpQpc() {
    return Detour_DeterministicMsvcpQpc(g_orig_AdvGameMsvcpQpc);
}

int64_t __cdecl Detour_AdvPhysicMsvcpQpc() {
    return Detour_DeterministicMsvcpQpc(g_orig_AdvPhysicMsvcpQpc);
}

int64_t __cdecl Detour_BasicGameMsvcpQpc() {
    return Detour_DeterministicMsvcpQpc(g_orig_BasicGameMsvcpQpc);
}

int64_t __cdecl Detour_AdvInterfMsvcpQpc() {
    return Detour_DeterministicMsvcpQpc(g_orig_AdvInterfMsvcpQpc);
}

void WINAPI Detour_AdvGameSleep(DWORD ms) {
    if (g_path_lockstep_barrier.load() && GetCurrentThreadId() == g_path_thread_id.load()) {
        // Advance fake steady_clock counter past the 10ms sleep_for deadline so it exits in 1 hop
        g_path_fake_qpc.fetch_add(100000000LL);
        uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
        if (g_adv_game && ret == g_adv_game + rva::GAME_PATH_SLEEP_RET_PASS) {
            g_path_pass_count.fetch_add(1);
            if (g_path_done_ev) SetEvent(g_path_done_ev);
            while (g_path_lockstep_barrier.load()) {
                uint8_t* pm = static_cast<uint8_t*>(g_path_manager);
                if (pm && *reinterpret_cast<volatile uint32_t*>(pm + 0x460) != 0) break;
                if (g_path_go_ev && WaitForSingleObject(g_path_go_ev, 50) == WAIT_OBJECT_0) break;
            }
            return;
        }
        if (g_adv_game && (ret == g_adv_game + rva::GAME_PATH_SLEEP_RET_MID1 ||
                           ret == g_adv_game + rva::GAME_PATH_SLEEP_RET_MID2)) {
            return; // no wall-clock 10ms mid-pass yield in lockstep
        }
    }
    if (g_orig_AdvGameSleep) g_orig_AdvGameSleep(ms);
    else Sleep(ms);
}

uintptr_t __cdecl Detour_AdvGameBeginThreadEx(
    void* sec, unsigned stack_sz, unsigned(__stdcall* start_addr)(void*),
    void* arglist, unsigned initflag, unsigned* thrdaddr)
{
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    bool is_path_thread = (g_adv_game && arglist &&
        reinterpret_cast<uintptr_t>(start_addr) == g_adv_game + rva::GAME_PATH_THREAD_ENTRY);
    if (is_path_thread) {
        g_path_manager = *reinterpret_cast<void**>(arglist);
        if (!g_path_go_ev)   g_path_go_ev   = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!g_path_done_ev) g_path_done_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    if (snap.bridge_connected && g_adv_game &&
        reinterpret_cast<uintptr_t>(start_addr) == g_adv_game + rva::GAME_AIMAP_THREAD_PROC) {
        LOG_INFO("Forcing adv_game AI map thread (0x%llX) to run synchronously on main thread for determinism",
                 static_cast<unsigned long long>(rva::GAME_AIMAP_THREAD_PROC));
        return 0;
    }
    unsigned local_tid = 0;
    unsigned* tid_ptr = thrdaddr ? thrdaddr : &local_tid;
    uintptr_t h = g_orig_AdvGameBeginThreadEx
        ? g_orig_AdvGameBeginThreadEx(sec, stack_sz, start_addr, arglist, initflag, tid_ptr)
        : 0;
    if (is_path_thread && h) {
        DWORD tid = *tid_ptr ? static_cast<DWORD>(*tid_ptr) : GetThreadId(reinterpret_cast<HANDLE>(h));
        g_path_thread_id.store(tid);
        LOG_INFO("Captured adv_game PathManager=%p PathThread TID=%lu", g_path_manager, tid);
    }
    return h;
}

bool path_manager_has_work_locked(const uint8_t* pm) {
    if (*reinterpret_cast<const volatile uint32_t*>(pm + 0x464) != 0) return true;
    if (*reinterpret_cast<const volatile uint32_t*>(pm + 0x11D4) != 0) return true;
    uint8_t* slots = *reinterpret_cast<uint8_t* const*>(pm + 0x360);
    uint32_t count = *reinterpret_cast<const uint32_t*>(pm + 0x36C);
    if (slots && count < 65536) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* sl = slots + static_cast<size_t>(i) * 0x350;
            if (sl[0x156] != 0 && (sl[0x10F] == 0 || sl[0x110] != 0)) {
                return true;
            }
        }
    }
    return false;
}

// Drain any newly queued PathManager work after ctrl_tick so async path completions
// never race across lockstep turns (returns immediately in 0ms on turns with no new work).
// Note: never touch [pm+0x3C8] — PathManager::update (0x1595D0) owns that handshake!
void wait_for_path_thread_idle() {
    uint8_t* pm = static_cast<uint8_t*>(g_path_manager);
    if (!pm) return;
    auto* cs = reinterpret_cast<CRITICAL_SECTION*>(pm + 0x0F0);
    for (int spin = 0; spin < 600; ++spin) {
        EnterCriticalSection(cs);
        bool has_work = path_manager_has_work_locked(pm);
        LeaveCriticalSection(cs);
        if (!has_work) return;
        Sleep(1);
    }
}

bool hook_iat_entry(HMODULE mod, const char* target_dll, const char* target_fn, void* detour, void** orig_out) {
    if (!mod) return false;
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto& imp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imp_dir.VirtualAddress) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + imp_dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dll_name, target_dll) != 0) continue;

        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* first_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
        for (; orig_thunk->u1.AddressOfData; ++orig_thunk, ++first_thunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(orig_thunk->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig_thunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(ibn->Name), target_fn) == 0) {
                DWORD old_prot = 0;
                if (VirtualProtect(&first_thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old_prot)) {
                    if (orig_out) *orig_out = reinterpret_cast<void*>(first_thunk->u1.Function);
                    first_thunk->u1.Function = reinterpret_cast<ULONGLONG>(detour);
                    DWORD dummy = 0;
                    VirtualProtect(&first_thunk->u1.Function, sizeof(void*), old_prot, &dummy);
                    LOG_INFO("Hooked IAT %s!%s", target_dll, target_fn);
                    return true;
                }
            }
        }
    }
    return false;
}

// =========================================================================
// Vtable Hook Detours
// =========================================================================

void __fastcall Detour_ObjmanDt1Log(void* objman, const char* msg) {
    if (msg && (strstr(msg, "outside") || strstr(msg, "gone") || strstr(msg, "base"))) {
        LOG_WARN("[DT1 ENGINE] %s", msg);
    }
    if (g_orig_dt1_log) g_orig_dt1_log(objman, msg);
}

uint32_t __fastcall Detour_ObjmanSimTickMark(void* objman, uint8_t is_begin, double sim_time) {
    // Ensure DT1 PRNG tracking stays ON whenever we're running
    if (objman) {
        *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(objman) + rva::OBJMAN_OFF_DT1_ENABLED) = 1;
    }
    uint32_t ret = g_orig_sim_tick_mark(objman, is_begin, sim_time);
    if (!is_begin) {
        tl_last_dt1_hash = ret;
        tl_got_dt1_hash = true;
    }
    return ret;
}

void ensure_objman_hooked(void* objman) {
    if (!objman || g_objman_vt_hooked.load()) return;
    g_objman = objman;
    *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(objman) + rva::OBJMAN_OFF_DT1_ENABLED) = 1;
    bool ok = hook::swap_vtable_slot(objman, rva::OBJMAN_VT_SIM_TICK_MARK,
                                     reinterpret_cast<void*>(&Detour_ObjmanSimTickMark),
                                     reinterpret_cast<void**>(&g_orig_sim_tick_mark));
    hook::swap_vtable_slot(objman, rva::OBJMAN_VT_DT1_LOG,
                           reinterpret_cast<void*>(&Detour_ObjmanDt1Log),
                           reinterpret_cast<void**>(&g_orig_dt1_log));
    if (ok) {
        g_objman_vt_hooked.store(true);
        LOG_INFO("Hooked i_objman->vtable[0x220/0x228] (DT1 sim tick hash & log) on objman=%p", objman);
    }
}

int __fastcall Detour_CtrltimerGetMode(void* ct) {
    if (tl_bg_capture_mode) {
        return 1; // Force engine's 0x13FA0 to call 0x14520 (SerializeOrder)
    }
    if (g_outer_lockstep_armed.load() || tl_in_lockstep_tick) {
        return 0; // Keep adv_interf UI 100% live & interactive even while TrackState.mode==2!
    }
    return g_orig_get_mode(ct);
}

void __fastcall Detour_CtrltimerRecordEvent(void* ct, const void* data, uint32_t size) {
    if (tl_capturing_order || tl_bg_capture_mode) {
        coop::LockstepManager::instance().on_local_order_captured(
            static_cast<const uint8_t*>(data), size);
        return;
    }
    if (tl_capturing_phase) {
        coop::LockstepManager::instance().on_local_phase_captured(
            static_cast<const uint8_t*>(data), size, tl_phase_is_end_plc);
        return;
    }
    g_orig_record_event(ct, data, size);
}

void __fastcall Detour_CtrltimerSetPaused(void* ct, uint8_t paused) {
    if (coop::LockstepManager::instance().is_lockstep_active() && !tl_in_lockstep_tick) {
        uint8_t cur = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x298);
        if (cur != (paused ? 1 : 0)) {
            LOG_INFO("Local pause change (%u -> %u) forwarded to lockstep bridge", cur, paused);
            coop::LockstepManager::instance().request_pause_toggle();
        }
        return;
    }
    g_orig_set_paused(ct, paused);
}

void __fastcall Detour_CtrltimerSetSpeed(void* ct, float speed) {
    if (coop::LockstepManager::instance().is_lockstep_active() && !tl_in_lockstep_tick) {
        uint16_t sp = static_cast<uint16_t>(speed * 100.0f + 0.5f);
        // Only forward when the game UI itself transitions to a NEW speed value
        // (avoids reverting F11 lockstep speed changes when adv_interf re-asserts 1.0x each frame!)
        if (sp > 0 && sp != g_last_ui_speed.load()) {
            g_last_ui_speed.store(sp);
            LOG_INFO("Local UI speed change (%.2fx) forwarded to lockstep bridge", speed);
            coop::LockstepManager::instance().request_speed_set(sp);
        }
        return;
    }
    g_orig_set_speed(ct, speed);
}

void ensure_ctrltimer_vt_hooked(void* ct) {
    if (!ct || g_ct_vt_hooked.load()) return;
    g_ctrltimer = ct;
    bool ok = true;
    ok &= hook::swap_vtable_slot(ct, rva::CTRLTIMER_VT_GET_MODE,
                                 reinterpret_cast<void*>(&Detour_CtrltimerGetMode),
                                 reinterpret_cast<void**>(&g_orig_get_mode));
    ok &= hook::swap_vtable_slot(ct, rva::CTRLTIMER_VT_RECORD_EVENT,
                                 reinterpret_cast<void*>(&Detour_CtrltimerRecordEvent),
                                 reinterpret_cast<void**>(&g_orig_record_event));
    ok &= hook::swap_vtable_slot(ct, rva::CTRLTIMER_VT_SET_PAUSED,
                                 reinterpret_cast<void*>(&Detour_CtrltimerSetPaused),
                                 reinterpret_cast<void**>(&g_orig_set_paused));
    ok &= hook::swap_vtable_slot(ct, rva::CTRLTIMER_VT_SET_SPEED,
                                 reinterpret_cast<void*>(&Detour_CtrltimerSetSpeed),
                                 reinterpret_cast<void**>(&g_orig_set_speed));
    if (ok) {
        g_ct_vt_hooked.store(true);
        LOG_INFO("Hooked i_ctrltimer vtable (+0x18/+0x28/+0x40/+0x48) on ct=%p", ct);
    }
}

int __fastcall Detour_TacticsIssueOrder(void* tac, void* ord, void* units, void* mods, uint8_t f1, int f2) {
    if (tl_bg_capture_mode) {
        // Suppress immediate local execution during 0x13FA0 capture; 0x14520 runs right after!
        return 0;
    }
    return g_orig_tactics_issue(tac, ord, units, mods, f1, f2);
}

void ensure_tactics_vt_hooked(void* intereff) {
    if (!intereff || g_tac_vt_hooked.load()) return;
    void* tac = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_TACTICS);
    if (!tac) return;
    if (hook::swap_vtable_slot(tac, rva::TACTICS_VT_ISSUE_ORDER,
                               reinterpret_cast<void*>(&Detour_TacticsIssueOrder),
                               reinterpret_cast<void**>(&g_orig_tactics_issue))) {
        g_tac_vt_hooked.store(true);
        LOG_INFO("Hooked i_tactics->vtable[0x80] on tac=%p", tac);
    }
}

// =========================================================================
// Inline Detours
// =========================================================================

void __fastcall Detour_ThreadPoolInit(void* pool, uint32_t num_threads) {
    LOG_INFO("ThreadPoolInit intercepted: requested=%u -> forcing 1 thread for Co-op determinism", num_threads);
    auto orig = reinterpret_cast<ThreadPoolInit_t>(g_hk_threadpool_init.trampoline);
    orig(pool, 1);
}

void arm_outer_lockstep_if_ready();

void __fastcall Detour_SetBattleSeed(void* objman, uint32_t seed) {
    ensure_objman_hooked(objman);
    // Also clamp live thread pool active count at objman+0x1798 if pool was already initialized
    uint32_t* pool_cnt = reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(objman) + 0x1798);
    if (*pool_cnt > 1) {
        LOG_INFO("Clamping i_objman ThreadPool active count %u -> 1 for determinism", *pool_cnt);
        *pool_cnt = 1;
    }
    uint32_t synced = 0;
    if (!coop::LockstepManager::instance().is_host() &&
        coop::LockstepManager::instance().has_synced_seed(synced)) {
        LOG_INFO("Client overriding DT1 battle_seed 0x%08X -> Host seed 0x%08X", seed, synced);
        seed = synced;
    } else {
        LOG_INFO("DT1 SetBattleSeed observed: 0x%08X (objman=%p)", seed, objman);
    }
    coop::LockstepManager::instance().on_battle_seed_observed(seed);
    g_det_rand_state.store(seed ^ 0x9E3779B9u);
    arm_outer_lockstep_if_ready();
    auto orig = reinterpret_cast<SetBattleSeed_t>(g_hk_set_seed.trampoline);
    orig(objman, seed);
}

struct RndTreeNode {
    RndTreeNode* left;     // +0x00
    RndTreeNode* parent;   // +0x08
    RndTreeNode* right;    // +0x10
    uint8_t      color;    // +0x18
    uint8_t      is_nil;   // +0x19
    uint8_t      pad[6];
    uint32_t*    state4;   // +0x20
    uint64_t     unk28;    // +0x28
    uint64_t     unk30;    // +0x30
    const char*  name;     // +0x38
    uint32_t     code;     // +0x40
};

struct GenSnapEntry {
    char     name[40];
    uint32_t code;
    uint32_t state0;
};
struct TurnGenSnap {
    uint32_t turn_id = 0xFFFFFFFFu;
    std::vector<GenSnapEntry> entries;
};
TurnGenSnap g_gen_ring[8];

void capture_dt1_ring(void* objman, uint32_t turn_id) {
    if (!objman) return;
    auto* head = *reinterpret_cast<RndTreeNode**>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
    if (!head) return;
    auto& slot = g_gen_ring[turn_id & 7u];
    slot.turn_id = turn_id;
    slot.entries.clear();
    RndTreeNode* cur = head->left;
    int count = 0;
    while (cur && !cur->is_nil && count < 4096) {
        if (cur->state4) {
            GenSnapEntry e{};
            strncpy_s(e.name, cur->name ? cur->name : "(null)", _TRUNCATE);
            e.code = cur->code;
            e.state0 = cur->state4[0];
            slot.entries.push_back(e);
        }
        count++;
        if (!cur->right->is_nil) {
            cur = cur->right;
            while (!cur->left->is_nil) cur = cur->left;
        } else {
            RndTreeNode* p = cur->parent;
            while (!p->is_nil && cur == p->right) { cur = p; p = p->parent; }
            cur = p;
        }
    }
}

void dump_dt1_ring_turn(uint32_t turn_id) {
    const auto& slot = g_gen_ring[turn_id & 7u];
    if (slot.turn_id != turn_id) {
        LOG_WARN("DT1 ring does not contain turn %u (has %u)", turn_id, slot.turn_id);
        return;
    }
    LOG_INFO("=== DT1 EXACT RING DUMP turn=%u (%zu gens) ===", turn_id, slot.entries.size());
    for (size_t i = 0; i < slot.entries.size(); ++i) {
        const auto& e = slot.entries[i];
        LOG_INFO("  RGEN[%04zu] %-32s code=%08X s0=%08X", i, e.name, e.code, e.state0);
    }
}

void dump_dt1_generators(void* objman, uint32_t turn_id) {
    if (!objman) return;
    auto* head = *reinterpret_cast<RndTreeNode**>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
    if (!head) return;
    RndTreeNode* cur = head->left;
    int count = 0;
    LOG_INFO("=== DT1 GENERATOR DUMP turn=%u ===", turn_id);
    while (cur && !cur->is_nil && count < 4096) {
        if (cur->state4) {
            LOG_INFO("  GEN[%04d] %-32s code=%08X state=%08X %08X %08X %08X",
                     count, cur->name ? cur->name : "(null)", cur->code,
                     cur->state4[0], cur->state4[1], cur->state4[2], cur->state4[3]);
        }
        count++;
        if (!cur->right->is_nil) {
            cur = cur->right;
            while (!cur->left->is_nil) cur = cur->left;
        } else {
            RndTreeNode* p = cur->parent;
            while (!p->is_nil && cur == p->right) { cur = p; p = p->parent; }
            cur = p;
        }
    }
}

uint8_t __fastcall Detour_ReadTrackFrame(uint8_t* ts, void* timer) {
    if (!g_outer_lockstep_armed.load()) {
        auto orig = reinterpret_cast<ReadTrackFrame_t>(g_hk_read_track_frame.trampoline);
        return orig(ts, timer);
    }

    auto& ls = coop::LockstepManager::instance();
    // Always clear stack/static pointer before populating (never let base_main free our static!)
    uintptr_t empty_vec[3] = {0, 0, 0};

    if (ls.is_lockstep_active() && ls.pop_next_turn(g_pending_turn)) {
        tl_has_pending_turn = true;
        tl_frame_had_turn   = true;
        g_active_slice.phys_ms   = g_pending_turn.paused ? 0 : g_pending_turn.phys_ms;
        g_active_slice.visual_dt = g_pending_turn.paused ? 0.0f : g_pending_turn.visual_dt;
        g_active_slice.flags     = g_pending_turn.paused ? (g_pending_turn.tick_flags | 4u) : (g_pending_turn.tick_flags & ~4u);

        // Lock OUTER frame_dt & frame_ms identically for ALL subsystems (i_animch, i_ctrltimer, etc.)!
        *reinterpret_cast<float*>(ts + 0x0C)    = g_active_slice.visual_dt;
        *reinterpret_cast<uint32_t*>(ts + 0x10) = g_active_slice.phys_ms;
        *reinterpret_cast<uint32_t*>(ts + 0x60) = 0; // skip file-replay mismatch log
        *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1; // has_frame = true

        uintptr_t slice_vec[3] = {
            reinterpret_cast<uintptr_t>(&g_active_slice),
            reinterpret_cast<uintptr_t>(&g_active_slice + 1),
            reinterpret_cast<uintptr_t>(&g_active_slice + 1)
        };
        memcpy(ts + 0x18, slice_vec, sizeof(slice_vec));
        return 1;
    }

    // Waiting for peer or between 50ms lockstep steps: ZERO outer frame_dt, ZERO ctrl_tick!
    tl_has_pending_turn = false;
    tl_frame_had_turn   = false;
    *reinterpret_cast<float*>(ts + 0x0C)    = 0.0f;
    *reinterpret_cast<uint32_t*>(ts + 0x10) = 0;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = 0;
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1;
    memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
    return 1;
}

void arm_outer_lockstep_if_ready() {
    if (!g_base_main || !g_adv_interf || g_outer_lockstep_armed.load()) return;
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (snap.bridge_connected) {
        auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
        uint8_t* ts = get_ts();
        uintptr_t empty_vec[3] = {0, 0, 0};
        memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
        *reinterpret_cast<uint32_t*>(ts + 0x00) = 2; // DT3 replay frame pump -> calls Detour_ReadTrackFrame!
        *reinterpret_cast<uint8_t*>(ts + 0x04)  = 1; // active = true
        *reinterpret_cast<uint32_t*>(ts + 0x60) = 0;
        *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1;
        g_outer_lockstep_armed.store(true);
        LOG_INFO("Armed outer DT3 frame pump (base_main!0x1ABF0) before Frame 0 for 100%% deterministic sim!");
    }
}

void engage_path_lockstep_barrier() {
    if (g_outer_lockstep_armed.load() && g_path_thread_id.load() != 0 && !g_path_lockstep_barrier.load()) {
        // Wait until all initial load work AND any PathManager [pm+0x3C8] pause handshake are idle (0)
        // so both Host and Client park at the EXACT same initial PathManager state before Turn 0!
        uint8_t* pm = static_cast<uint8_t*>(g_path_manager);
        if (pm) {
            auto* cs = reinterpret_cast<CRITICAL_SECTION*>(pm + 0x0F0);
            for (int spin = 0; spin < 600; ++spin) {
                EnterCriticalSection(cs);
                bool busy = path_manager_has_work_locked(pm) ||
                            (*reinterpret_cast<volatile uint32_t*>(pm + 0x3C8) == 1);
                LeaveCriticalSection(cs);
                if (!busy) break;
                Sleep(1);
            }
        }
        if (g_orig_AdvGameMsvcpQpc) {
            // Seed fake QPC above current real QPC so any in-progress sleep_for(10ms)
            // exits immediately on Turn 0's first SetEvent(g_path_go_ev)!
            g_path_fake_qpc.store(g_orig_AdvGameMsvcpQpc() + 100000000LL);
        }
        if (g_path_done_ev) ResetEvent(g_path_done_ev);
        g_path_lockstep_barrier.store(true);
        if (g_path_done_ev) {
            DWORD wr = WaitForSingleObject(g_path_done_ev, 5000);
            uint32_t p3c8 = pm ? *reinterpret_cast<volatile uint32_t*>(pm + 0x3C8) : 0;
            LOG_INFO("Engaged Path thread lockstep barrier (park_wait=%s, pm+3C8=%u)",
                     wr == WAIT_OBJECT_0 ? "OK" : "TIMEOUT", p3c8);
        }
    }
}

void __fastcall Detour_CtrltimerTick(void* ct, float real_dt, uint32_t arg3) {
    auto orig = reinterpret_cast<CtrltimerTick_t>(g_hk_ctrltimer_tick.trampoline);
    ensure_ctrltimer_vt_hooked(ct);

    void* objman = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ct) + 0x60);
    ensure_objman_hooked(objman);

    arm_outer_lockstep_if_ready();
    auto& ls = coop::LockstepManager::instance();
    if (!g_outer_lockstep_armed.load()) {
        // Offline / Single-Player mode: completely untouched (+ passive DT1 diagnostics)
        tl_got_dt1_hash = false;
        orig(ct, real_dt, arg3);
        if (tl_got_dt1_hash) {
            ls.on_sp_diag_tick(tl_last_dt1_hash);
        }
        return;
    }

    // Outer DT3 lockstep frame pump is armed!
    uint8_t* ct_track_enabled = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x2A9);
    uint8_t saved_ct_flag = *ct_track_enabled;
    *ct_track_enabled = 1;

    if (!tl_has_pending_turn) {
        // Render-only frame: skip i_ctrltimer::tick completely so neither ctrl_tick nor
        // objman's DT1 frame counter advances between committed lockstep turns!
        *ct_track_enabled = saved_ct_flag;
        return;
    }

    tl_in_lockstep_tick = true;

    // Ensure Path thread 1-pass/turn barrier is engaged before any lockstep turn runs!
    engage_path_lockstep_barrier();

    // 1. Apply committed pause & speed state identically on both peers
    uint8_t* paused_ptr = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x298);
    *paused_ptr = g_pending_turn.paused ? 1 : 0;
    if (g_orig_set_speed && g_pending_turn.speed_x100 > 0) {
        g_orig_set_speed(ct, static_cast<float>(g_pending_turn.speed_x100) / 100.0f);
    }

    // 2. Inject all committed orders & phase events via engine's OWN DT3 replay_event!
    if (g_adv_interf && g_intereff && !g_pending_turn.events.empty()) {
        auto replay_fn = reinterpret_cast<ReplayEvent_t>(g_adv_interf + rva::INTERF_REPLAY_EVENT);
        for (const auto& ev : g_pending_turn.events) {
            if (ev.size() >= 8) {
                uint32_t kind = 0;
                memcpy(&kind, ev.data(), 4);
                if (kind == 3) {
                    uint32_t p = 0;
                    memcpy(&p, ev.data() + 4, 4);
                    *paused_ptr = (p != 0) ? 1 : 0;
                    continue;
                }
            }
            if (!ev.empty()) {
                uint32_t kind = 0;
                if (ev.size() >= 4) memcpy(&kind, ev.data(), 4);
                if (kind == 2) {
                    ScopedTacPlcLock plc_lock;
                    LOG_INFO("Replaying DT3d phase/placement event (%zu bytes) on turn %u", ev.size(), g_pending_turn.turn_id);
                    replay_fn(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()));
                } else {
                    replay_fn(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()));
                }
            }
        }
    }

    // 3. Step the exact TickSlice already placed in TrackState by Detour_ReadTrackFrame!
    tl_got_dt1_hash = false;
    orig(ct, g_active_slice.visual_dt, arg3);

    // 3b. Wait for any async terrain/trench/crater rebuild on i_orender ([intereff+0x210]->vt[0x70])
    // BEFORE stepping Path thread or starting the next turn, so terrain heightmap & trench geometry
    // are 100% finalized on the exact same turn on both Host and Client!
    auto wait_orender_idle = [](void* intereff_ptr) {
        if (!intereff_ptr) return;
        void* sub210 = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff_ptr) + 0x210);
        if (!sub210) return;
        using IsBusy_t = uint8_t(__fastcall*)(void*);
        auto vt = *reinterpret_cast<void***>(sub210);
        auto is_busy = reinterpret_cast<IsBusy_t>(vt[0x70 / 8]);
        for (int w = 0; w < 500 && is_busy(sub210); ++w) {
            Sleep(1);
        }
    };
    if (!g_pending_turn.paused) {
        wait_orender_idle(g_intereff);
    }

    // 4. Drain Path thread deterministically per unpaused turn so every queued path request
    // completes on the exact same turn on both Host and Client!
    if (g_path_lockstep_barrier.load() && !g_pending_turn.paused && g_path_go_ev && g_path_done_ev) {
        uint8_t* pm = static_cast<uint8_t*>(g_path_manager);
        for (int pass = 0; pass < 32; ++pass) {
            ResetEvent(g_path_done_ev);
            SetEvent(g_path_go_ev);
            WaitForSingleObject(g_path_done_ev, 2000);
            if (!pm) break;
            auto* cs = reinterpret_cast<CRITICAL_SECTION*>(pm + 0x0F0);
            EnterCriticalSection(cs);
            bool more = (*reinterpret_cast<volatile uint32_t*>(pm + 0x3C8) == 0) &&
                        path_manager_has_work_locked(pm);
            LeaveCriticalSection(cs);
            if (!more) break;
        }
    }

    // Clear tick_slices pointer immediately after stepping so nothing holds a dangling pointer
    auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
    uint8_t* ts = get_ts();
    uintptr_t empty_vec[3] = {0, 0, 0};
    memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
    *ct_track_enabled = saved_ct_flag;

    tl_in_lockstep_tick = false;
    tl_has_pending_turn = false;

    uint32_t sim_ms = g_sim_time_ms.fetch_add(g_active_slice.phys_ms) + g_active_slice.phys_ms;
    uint32_t dt1_hash = tl_got_dt1_hash ? tl_last_dt1_hash : 0;
    ls.on_turn_executed(g_pending_turn.turn_id, dt1_hash, sim_ms);

    static uint16_t s_prev_spd = 100;
    static bool s_prev_pau = false;
    if (g_pending_turn.speed_x100 != s_prev_spd || g_pending_turn.paused != s_prev_pau) {
        LOG_INFO("Turn %u CTRL transition: paused=%d->%d speed=%u->%u phys_ms=%u vdt=%.3f hash=0x%08X",
                 g_pending_turn.turn_id, s_prev_pau ? 1 : 0, g_pending_turn.paused ? 1 : 0,
                 s_prev_spd, g_pending_turn.speed_x100, g_active_slice.phys_ms, g_active_slice.visual_dt, dt1_hash);
        s_prev_spd = g_pending_turn.speed_x100;
        s_prev_pau = g_pending_turn.paused;
    }

    static bool s_diag_dump_enabled = (getenv("GTMF_COOP_DUMP_DESYNC") != nullptr);
    static bool s_dumped_on_desync = false;
    if (s_diag_dump_enabled) {
        capture_dt1_ring(objman, g_pending_turn.turn_id);
        if (!s_dumped_on_desync && ls.get_hud_snapshot().desync_detected) {
            s_dumped_on_desync = true;
            uint32_t dt = ls.get_hud_snapshot().desync_turn;
            LOG_WARN("Desync diag: pp=%u", g_path_pass_count.load());
            dump_dt1_ring_turn(dt);
            if (dt > 0) dump_dt1_ring_turn(dt - 1);
        }
    }
}

int __fastcall Detour_IssueOrder(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2) {
    g_intereff = intereff;
    ensure_tactics_vt_hooked(intereff);
    void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
    ensure_ctrltimer_vt_hooked(ct);

    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        // Serialize via game's own DT3 serializer (0x14520 -> record_event hook -> Bridge) and defer execution!
        auto ser_fn = reinterpret_cast<SerializeOrder_t>(g_adv_interf + rva::INTERF_SERIALIZE_ORDER);
        tl_capturing_order = true;
        ser_fn(intereff, play_snd, ord, units, mods, f1, f2);
        tl_capturing_order = false;
        return 0;
    }

    auto orig = reinterpret_cast<IssueOrder_t>(g_hk_issue_order.trampoline);
    return orig(intereff, play_snd, ord, units, mods, f1, f2);
}

void __fastcall Detour_IssueBgOrder(void* intereff) {
    g_intereff = intereff;
    ensure_tactics_vt_hooked(intereff);
    void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
    ensure_ctrltimer_vt_hooked(ct);

    auto orig = reinterpret_cast<IssueBgOrder_t>(g_hk_issue_bg_order.trampoline);
    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        tl_bg_capture_mode = true;
        orig(intereff);
        tl_bg_capture_mode = false;
        return;
    }
    orig(intereff);
}

void __fastcall Detour_AnimchUpdate(void* animch, float dt) {
    g_animch = animch;
    if (g_outer_lockstep_armed.load() && animch) {
        // Skip render-only wait frames so i_animch::update (and its animch PRNG) runs
        // EXACTLY once per committed lockstep turn on both peers, independent of render FPS!
        if (!tl_frame_had_turn) {
            return;
        }
        // Outside ctrl_tick, enforce exact lockstep visual_dt (0.0f when paused) so idle-anim
        // timers never drift on wall-clock frame times; inside ctrl_tick keep engine's own dt!
        if (!tl_in_lockstep_tick) {
            dt = g_active_slice.visual_dt;
            if (dt <= 0.0f) return;
        }
        // Zero camera-distance LOD pose_update_period (+0xD4) for all humans so both peers
        // compute identical skeleton poses regardless of where each player's camera is looking!
        uint8_t* humans = *reinterpret_cast<uint8_t**>(reinterpret_cast<uintptr_t>(animch) + 0x1C0);
        uint32_t n_hum  = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(animch) + 0x1CC);
        if (humans && n_hum < 65536) {
            for (uint32_t i = 0; i < n_hum; ++i) {
                *reinterpret_cast<float*>(humans + static_cast<size_t>(i) * 0x290 + 0xD4) = 0.0f;
            }
        }
    }
    auto orig = reinterpret_cast<AnimchUpdate_t>(g_hk_animch_update.trampoline);
    orig(animch, dt);
}

void __fastcall Detour_InterfUpdate(void* intereff, float dt) {
    if (g_intereff != intereff) {
        g_intereff = intereff;
        LOG_INFO("Captured i_intereff=%p on Frame-1 update", intereff);
        ensure_tactics_vt_hooked(intereff);
        void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
        ensure_ctrltimer_vt_hooked(ct);
        coop::LockstepManager::instance().on_battle_loaded();
        arm_outer_lockstep_if_ready();
        engage_path_lockstep_barrier();
    }
    arm_outer_lockstep_if_ready();
    if (coop::LockstepManager::instance().is_host() &&
        coop::LockstepManager::instance().consume_pending_start_battle_trigger()) {
        LOG_INFO("Host executing synchronized End Placement + Start Battle trigger");
        ScopedTacPlcLock plc_lock;
        auto ser_phase = reinterpret_cast<SerializePhase_t>(g_adv_interf + rva::INTERF_SERIALIZE_PHASE);
        tl_capturing_phase = true;
        tl_phase_is_end_plc = true;
        ser_phase(intereff, 1); // DT3d phase=1 (end of placement + RNG snapshot)
        tl_phase_is_end_plc = false;
        ser_phase(intereff, 0); // DT3d phase=2 (start of battle)
        tl_capturing_phase = false;
    }
    auto orig = reinterpret_cast<InterfUpdate_t>(g_hk_interf_update.trampoline);
    // Gate post-placement progressive trench digging / fortification finalization (adv_interf!0x558AE,
    // controlled by [intereff+0x1009] / [intereff+0x0E7C]) so it ONLY steps on committed unpaused
    // lockstep turns — never on render-only wait frames or paused turns!
    uint8_t* dig_active = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + 0x1009);
    uint8_t saved_dig = *dig_active;
    bool mask_dig = g_outer_lockstep_armed.load() && (!tl_frame_had_turn || g_pending_turn.paused);
    if (mask_dig && saved_dig) {
        *dig_active = 0;
    }
    // Wait for terrain/trencher async queue ([intereff+0x210]->vt[0x70]) on committed turns so
    // both Host and Client advance [intereff+0x0E7C] on the EXACT same lockstep turn!
    auto wait_sub210 = [&]() {
        void* sub210 = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + 0x210);
        if (sub210) {
            using IsBusy_t = uint8_t(__fastcall*)(void*);
            auto vt = *reinterpret_cast<void***>(sub210);
            auto is_busy = reinterpret_cast<IsBusy_t>(vt[0x70 / 8]);
            for (int w = 0; w < 500 && is_busy(sub210); ++w) {
                Sleep(1);
            }
        }
    };
    if (!mask_dig && saved_dig && g_outer_lockstep_armed.load()) {
        uint8_t* f100a = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + 0x100A);
        if (*f100a) wait_sub210();
    }
    orig(intereff, dt);
    if (!mask_dig && g_outer_lockstep_armed.load() && (*dig_active || saved_dig)) {
        wait_sub210();
    }
    if (mask_dig && saved_dig) {
        *dig_active = saved_dig;
    }
}

uint8_t __fastcall Detour_DoEndPlacement(void* intereff) {
    g_intereff = intereff;
    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        LOG_INFO("Intercepted local End Placement in Co-op mode");
        if (coop::LockstepManager::instance().is_host()) {
            ScopedTacPlcLock plc_lock;
            auto ser_phase = reinterpret_cast<SerializePhase_t>(g_adv_interf + rva::INTERF_SERIALIZE_PHASE);
            tl_capturing_phase = true;
            tl_phase_is_end_plc = true;
            ser_phase(intereff, 1);
            tl_capturing_phase = false;
        }
        coop::LockstepManager::instance().request_deploy_ready();
        return 0; // Executed synchronously via DT3d replay_event once committed!
    }
    auto orig = reinterpret_cast<PhaseFn_t>(g_hk_end_placement.trampoline);
    return orig(intereff);
}

uint8_t __fastcall Detour_DoStartBattle(void* intereff) {
    g_intereff = intereff;
    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        LOG_INFO("Intercepted local Start Battle in Co-op mode");
        if (coop::LockstepManager::instance().is_host()) {
            ScopedTacPlcLock plc_lock;
            auto ser_phase = reinterpret_cast<SerializePhase_t>(g_adv_interf + rva::INTERF_SERIALIZE_PHASE);
            tl_capturing_phase = true;
            tl_phase_is_end_plc = false;
            ser_phase(intereff, 0);
            tl_capturing_phase = false;
        }
        coop::LockstepManager::instance().request_deploy_ready();
        return 0;
    }
    auto orig = reinterpret_cast<PhaseFn_t>(g_hk_start_battle.trampoline);
    return orig(intereff);
}

// =========================================================================
// IAT Hook on base_shell!CreateProcessA (Host syncs tacgame_image.cfgpack!)
// =========================================================================

BOOL WINAPI Detour_ShellCreateProcessA(
    LPCSTR lpApplicationName, LPSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes, LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles, DWORD dwCreationFlags, LPVOID lpEnvironment,
    LPCSTR lpCurrentDirectory, LPSTARTUPINFOA lpStartupInfo, LPPROCESS_INFORMATION lpProcessInformation)
{
    std::string cmd = lpCommandLine ? lpCommandLine : "";
    LOG_INFO("base_shell CreateProcessA: app=%s cmd=%s",
             lpApplicationName ? lpApplicationName : "(null)", cmd.c_str());
    g_last_tac_cmdline = cmd;

    // If opgame is spawning tacgame on Host, stream tacgame_image.cfgpack to Client BEFORE launching!
    if (cmd.find("tacgame") != std::string::npos ||
        GetFileAttributesA("data\\common\\shared\\config\\tacgame_image.cfgpack") != INVALID_FILE_ATTRIBUTES) {
        if (coop::LockstepManager::instance().is_host()) {
            coop::LockstepManager::instance().on_host_launching_tacgame(
                "data\\common\\shared\\config\\tacgame_image.cfgpack", 0);
            Sleep(150); // Give pipe a brief moment to flush before opgame exits
        }
    }

    return g_orig_CreateProcessA(lpApplicationName, lpCommandLine, lpProcessAttributes, lpThreadAttributes,
                                 bInheritHandles, dwCreationFlags, lpEnvironment, lpCurrentDirectory,
                                 lpStartupInfo, lpProcessInformation);
}

bool hook_iat_createprocess(HMODULE mod) {
    if (!mod) return false;
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto& imp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imp_dir.VirtualAddress) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + imp_dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dll_name, "KERNEL32.dll") != 0) continue;

        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* first_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
        for (; orig_thunk->u1.AddressOfData; ++orig_thunk, ++first_thunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(orig_thunk->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig_thunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(ibn->Name), "CreateProcessA") == 0) {
                DWORD old_prot = 0;
                if (VirtualProtect(&first_thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old_prot)) {
                    g_orig_CreateProcessA = reinterpret_cast<CreateProcessA_t>(first_thunk->u1.Function);
                    first_thunk->u1.Function = reinterpret_cast<ULONGLONG>(&Detour_ShellCreateProcessA);
                    DWORD dummy = 0;
                    VirtualProtect(&first_thunk->u1.Function, sizeof(void*), old_prot, &dummy);
                    LOG_INFO("Hooked base_shell IAT CreateProcessA");
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

bool install_all_hooks(bool& out_is_tacgame) {
    HMODULE h_shell  = GetModuleHandleA("base_shell.codelib");
    HMODULE h_main   = GetModuleHandleA("base_main.codelib");
    HMODULE h_interf = GetModuleHandleA("adv_interf.codelib");
    HMODULE h_game      = GetModuleHandleA("adv_game.codelib");
    HMODULE h_physic    = GetModuleHandleA("adv_physic.codelib");
    HMODULE h_bgame     = GetModuleHandleA("basic_game.codelib");
    HMODULE h_bphysic   = GetModuleHandleA("basic_physic.codelib");
    HMODULE h_opgame    = GetModuleHandleA("adv_opgame.codelib");

    g_base_shell = reinterpret_cast<uintptr_t>(h_shell);
    g_base_main  = reinterpret_cast<uintptr_t>(h_main);
    g_adv_interf = reinterpret_cast<uintptr_t>(h_interf);
    g_adv_game   = reinterpret_cast<uintptr_t>(h_game);

    out_is_tacgame = (h_interf != nullptr);

    LOG_INFO("Loaded modules: base_shell=%p base_main=%p adv_interf=%p adv_opgame=%p -> mode=%s",
             h_shell, h_main, h_interf, h_opgame, out_is_tacgame ? "TACGAME" : "OPGAME");

    bool ok = true;
    if (h_shell) {
        ok &= hook::install_inline(
            g_hk_threadpool_init,
            reinterpret_cast<void*>(g_base_shell + rva::SHELL_THREADPOOL_INIT),
            reinterpret_cast<void*>(&Detour_ThreadPoolInit), 15);
        ok &= hook::install_inline(
            g_hk_set_seed,
            reinterpret_cast<void*>(g_base_shell + rva::SHELL_SET_BATTLE_SEED),
            reinterpret_cast<void*>(&Detour_SetBattleSeed), 15);
        hook_iat_createprocess(h_shell);
        if (out_is_tacgame) {
            hook_iat_entry(h_shell, "api-ms-win-crt-utility-l1-1-0.dll", "rand",
                           reinterpret_cast<void*>(&Detour_BaseShellRand),
                           reinterpret_cast<void**>(&g_orig_BaseShellRand));
        }
    }
    if (h_main) {
        hook_iat_entry(h_main, "USER32.dll", "GetForegroundWindow",
                       reinterpret_cast<void*>(&Detour_MainGetForegroundWindow),
                       reinterpret_cast<void**>(&g_orig_GetForegroundWindow));
        if (out_is_tacgame) {
            hook_iat_entry(h_main, "KERNEL32.dll", "QueryPerformanceCounter",
                           reinterpret_cast<void*>(&Detour_BaseMainQPC),
                           reinterpret_cast<void**>(&g_orig_BaseMainQPC));
        }
    }
    if (h_physic && out_is_tacgame) {
        apply_physic_ptrhash_patches(reinterpret_cast<uintptr_t>(h_physic));
        hook_iat_entry(h_physic, "KERNEL32.dll", "GetTickCount",
                       reinterpret_cast<void*>(&Detour_AdvPhysicGetTickCount),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicGetTickCount));
        hook_iat_entry(h_physic, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_AdvPhysicQPC),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicQPC));
        hook_iat_entry(h_physic, "MSVCP140.dll", "_Query_perf_counter",
                       reinterpret_cast<void*>(&Detour_AdvPhysicMsvcpQpc),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicMsvcpQpc));
    }
    if (h_bgame && out_is_tacgame) {
        hook_iat_entry(h_bgame, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_BasicGameQPC),
                       reinterpret_cast<void**>(&g_orig_BasicGameQPC));
        hook_iat_entry(h_bgame, "MSVCP140.dll", "_Query_perf_counter",
                       reinterpret_cast<void*>(&Detour_BasicGameMsvcpQpc),
                       reinterpret_cast<void**>(&g_orig_BasicGameMsvcpQpc));
        hook_iat_entry(h_bgame, "api-ms-win-crt-utility-l1-1-0.dll", "rand",
                       reinterpret_cast<void*>(&Detour_BasicGameRand),
                       reinterpret_cast<void**>(&g_orig_BasicGameRand));
    }
    if (h_bphysic && out_is_tacgame) {
        hook_iat_entry(h_bphysic, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_BasicPhysicQPC),
                       reinterpret_cast<void**>(&g_orig_BasicPhysicQPC));
    }
    if (h_game && out_is_tacgame) {
        hook_iat_entry(h_game, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_AdvGameQPC),
                       reinterpret_cast<void**>(&g_orig_AdvGameQPC));
        hook_iat_entry(h_game, "KERNEL32.dll", "Sleep",
                       reinterpret_cast<void*>(&Detour_AdvGameSleep),
                       reinterpret_cast<void**>(&g_orig_AdvGameSleep));
        hook_iat_entry(h_game, "MSVCP140.dll", "_Query_perf_counter",
                       reinterpret_cast<void*>(&Detour_AdvGameMsvcpQpc),
                       reinterpret_cast<void**>(&g_orig_AdvGameMsvcpQpc));
        hook_iat_entry(h_game, "api-ms-win-crt-runtime-l1-1-0.dll", "_beginthreadex",
                       reinterpret_cast<void*>(&Detour_AdvGameBeginThreadEx),
                       reinterpret_cast<void**>(&g_orig_AdvGameBeginThreadEx));
        ok &= hook::install_inline(
            g_hk_animch_update,
            reinterpret_cast<void*>(g_adv_game + rva::GAME_ANIMCH_UPDATE),
            reinterpret_cast<void*>(&Detour_AnimchUpdate), 16);
    }
    if (h_main && out_is_tacgame) {
        ok &= hook::install_inline(
            g_hk_ctrltimer_tick,
            reinterpret_cast<void*>(g_base_main + rva::MAIN_CTRLTIMER_TICK),
            reinterpret_cast<void*>(&Detour_CtrltimerTick), 14);
        ok &= hook::install_inline(
            g_hk_read_track_frame,
            reinterpret_cast<void*>(g_base_main + rva::MAIN_READ_TRACK_FRAME),
            reinterpret_cast<void*>(&Detour_ReadTrackFrame), 16);
    }
    if (h_interf) {
        hook_iat_entry(h_interf, "api-ms-win-crt-utility-l1-1-0.dll", "rand",
                       reinterpret_cast<void*>(&Detour_AdvInterfRand),
                       reinterpret_cast<void**>(&g_orig_AdvInterfRand));
        ok &= hook::install_inline(
            g_hk_issue_order,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_ISSUE_ORDER),
            reinterpret_cast<void*>(&Detour_IssueOrder), 17);
        ok &= hook::install_inline(
            g_hk_issue_bg_order,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_ISSUE_BG_ORDER),
            reinterpret_cast<void*>(&Detour_IssueBgOrder), 16);
        ok &= hook::install_inline(
            g_hk_end_placement,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_DO_END_PLACEMENT),
            reinterpret_cast<void*>(&Detour_DoEndPlacement), 16);
        ok &= hook::install_inline(
            g_hk_start_battle,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_DO_START_BATTLE),
            reinterpret_cast<void*>(&Detour_DoStartBattle), 16);
        ok &= hook::install_inline(
            g_hk_interf_update,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_FRAME_UPDATE),
            reinterpret_cast<void*>(&Detour_InterfUpdate), 18);
    }

    LOG_INFO("Engine hooks install result: %s", ok ? "ALL OK" : "PARTIAL/FAILED");
    return ok;
}

void remove_all_hooks() {
    g_path_lockstep_barrier.store(false);
    if (g_path_go_ev) SetEvent(g_path_go_ev);
    if (g_base_main && g_outer_lockstep_armed.exchange(false)) {
        auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
        uint8_t* ts = get_ts();
        uintptr_t empty_vec[3] = {0, 0, 0};
        memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
        *reinterpret_cast<uint32_t*>(ts + 0x00) = 0;
        *reinterpret_cast<uint8_t*>(ts + 0x04)  = 0;
    }
    remove_physic_ptrhash_patches();
    hook::remove_inline(g_hk_animch_update);
    hook::remove_inline(g_hk_interf_update);
    hook::remove_inline(g_hk_start_battle);
    hook::remove_inline(g_hk_end_placement);
    hook::remove_inline(g_hk_issue_bg_order);
    hook::remove_inline(g_hk_issue_order);
    hook::remove_inline(g_hk_read_track_frame);
    hook::remove_inline(g_hk_ctrltimer_tick);
    hook::remove_inline(g_hk_set_seed);
    hook::remove_inline(g_hk_threadpool_init);
}

void set_game_hwnd(void* hwnd) {
    g_game_hwnd.store(static_cast<HWND>(hwnd));
}

void poll_background_actions() {
    // Handle Client auto-launch into tacgame when synced tacgame_image.cfgpack arrives in opgame!
    if (coop::LockstepManager::instance().consume_pending_client_tac_launch()) {
        LOG_INFO("Client auto-launching tactical battle from synced tacgame_image.cfgpack!");
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        char cmd[] = "\"starter_x64.exe\" root\\programs\\tacgame.progpack";
        if (CreateProcessA(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            LOG_ERROR("Client failed to launch tacgame (%lu)", GetLastError());
        }
    }
}

} // namespace gtmf::engine
