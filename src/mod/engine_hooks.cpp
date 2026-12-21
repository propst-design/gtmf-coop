#include "engine_hooks.h"
#include "lockstep.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <cstring>
#include <atomic>
#include <string>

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
coop::CommittedTurn   g_pending_turn;
TickSlice             g_active_slice{};
std::atomic<bool>     g_outer_lockstep_armed{false};

std::atomic<bool> g_objman_vt_hooked{false};
std::atomic<bool> g_ct_vt_hooked{false};
std::atomic<bool> g_tac_vt_hooked{false};
std::atomic<uint32_t> g_sim_time_ms{0};
std::atomic<uint16_t> g_last_sent_speed{100};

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

BOOL WINAPI Detour_AdvGameQPC(LARGE_INTEGER* out) {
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
    return g_orig_AdvGameQPC ? g_orig_AdvGameQPC(out) : QueryPerformanceCounter(out);
}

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

uintptr_t __cdecl Detour_AdvGameBeginThreadEx(
    void* sec, unsigned stack_sz, unsigned(__stdcall* start_addr)(void*),
    void* arglist, unsigned initflag, unsigned* thrdaddr)
{
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (g_adv_game && arglist &&
        reinterpret_cast<uintptr_t>(start_addr) == g_adv_game + rva::GAME_PATH_THREAD_ENTRY) {
        g_path_manager = *reinterpret_cast<void**>(arglist);
        LOG_INFO("Captured adv_game PathManager=%p from Path thread startup", g_path_manager);
    }
    if (snap.bridge_connected && g_adv_game &&
        reinterpret_cast<uintptr_t>(start_addr) == g_adv_game + rva::GAME_AIMAP_THREAD_PROC) {
        LOG_INFO("Forcing adv_game AI map thread (0x%llX) to run synchronously on main thread for determinism",
                 static_cast<unsigned long long>(rva::GAME_AIMAP_THREAD_PROC));
        return 0;
    }
    return g_orig_AdvGameBeginThreadEx
        ? g_orig_AdvGameBeginThreadEx(sec, stack_sz, start_addr, arglist, initflag, thrdaddr)
        : 0;
}

void wait_for_path_thread_idle() {
    uint8_t* pm = static_cast<uint8_t*>(g_path_manager);
    if (!pm) return;
    auto* cs = reinterpret_cast<CRITICAL_SECTION*>(pm + 0x0F0);
    for (int spin = 0; spin < 500; ++spin) {
        bool any_pending = false;
        EnterCriticalSection(cs);
        if (*reinterpret_cast<volatile uint32_t*>(pm + 0x11D4) != 0) {
            any_pending = true;
        }
        uint8_t* slots = *reinterpret_cast<uint8_t**>(pm + 0x360);
        uint32_t count = *reinterpret_cast<uint32_t*>(pm + 0x36C);
        if (!any_pending && slots && count < 65536) {
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* sl = slots + static_cast<size_t>(i) * 0x350;
                if (sl[0x156] != 0 && (sl[0x10F] == 0 || sl[0x110] != 0)) {
                    any_pending = true;
                    break;
                }
            }
        }
        LeaveCriticalSection(cs);
        if (!any_pending) break;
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
        if (sp > 0 && sp != g_last_sent_speed.load()) {
            g_last_sent_speed.store(sp);
            LOG_INFO("Local speed change (%.2fx) forwarded to lockstep bridge", speed);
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

    // 1. Apply committed pause & speed state identically on both peers
    uint8_t* paused_ptr = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x298);
    *paused_ptr = g_pending_turn.paused ? 1 : 0;
    if (g_orig_set_speed && g_pending_turn.speed_x100 > 0) {
        g_last_sent_speed.store(g_pending_turn.speed_x100);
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
    // Hold PathManager's re-entrant CS (+0x0F0) during ctrl_tick so the async Path thread
    // can NEVER mutate path results mid-tick, then drain all newly-queued paths before next turn!
    CRITICAL_SECTION* pm_cs = g_path_manager
        ? reinterpret_cast<CRITICAL_SECTION*>(static_cast<uint8_t*>(g_path_manager) + 0x0F0)
        : nullptr;
    if (pm_cs) EnterCriticalSection(pm_cs);
    tl_got_dt1_hash = false;
    orig(ct, g_active_slice.visual_dt, arg3);
    if (pm_cs) LeaveCriticalSection(pm_cs);

    // 4. Drain async Path thread before next turn so path completions never race across turns!
    wait_for_path_thread_idle();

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
    if (g_outer_lockstep_armed.load() && animch) {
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
    orig(intereff, dt);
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
    HMODULE h_game   = GetModuleHandleA("adv_game.codelib");
    HMODULE h_physic = GetModuleHandleA("adv_physic.codelib");
    HMODULE h_opgame = GetModuleHandleA("adv_opgame.codelib");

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
    }
    if (h_main) {
        hook_iat_entry(h_main, "USER32.dll", "GetForegroundWindow",
                       reinterpret_cast<void*>(&Detour_MainGetForegroundWindow),
                       reinterpret_cast<void**>(&g_orig_GetForegroundWindow));
    }
    if (h_physic && out_is_tacgame) {
        hook_iat_entry(h_physic, "KERNEL32.dll", "GetTickCount",
                       reinterpret_cast<void*>(&Detour_AdvPhysicGetTickCount),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicGetTickCount));
    }
    if (h_game && out_is_tacgame) {
        hook_iat_entry(h_game, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_AdvGameQPC),
                       reinterpret_cast<void**>(&g_orig_AdvGameQPC));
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
    if (g_base_main && g_outer_lockstep_armed.exchange(false)) {
        auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
        uint8_t* ts = get_ts();
        uintptr_t empty_vec[3] = {0, 0, 0};
        memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
        *reinterpret_cast<uint32_t*>(ts + 0x00) = 0;
        *reinterpret_cast<uint8_t*>(ts + 0x04)  = 0;
    }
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
