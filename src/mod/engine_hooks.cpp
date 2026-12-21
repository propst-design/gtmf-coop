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

// Inline hooks
hook::InlineHook g_hk_set_seed;
hook::InlineHook g_hk_ctrltimer_tick;
hook::InlineHook g_hk_issue_order;
hook::InlineHook g_hk_issue_bg_order;
hook::InlineHook g_hk_end_placement;
hook::InlineHook g_hk_start_battle;
hook::InlineHook g_hk_interf_update;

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
void* g_objman    = nullptr;
void* g_ctrltimer = nullptr;
void* g_intereff  = nullptr;

// Vtable originals
using ObjmanSimTickMark_t  = uint32_t(__fastcall*)(void* objman, uint8_t is_begin, double sim_time);
using CtrltimerSetSpeed_t  = void(__fastcall*)(void* ct, float speed);
using CtrltimerSetPaused_t = void(__fastcall*)(void* ct, uint8_t paused);
using CtrltimerGetMode_t   = int(__fastcall*)(void* ct);
using CtrltimerRecordEv_t  = void(__fastcall*)(void* ct, const void* data, uint32_t size);
using TacticsIssueOrder_t  = int(__fastcall*)(void* tac, void* ord, void* units, void* mods, uint8_t f1, int f2);

ObjmanSimTickMark_t  g_orig_sim_tick_mark  = nullptr;
CtrltimerSetSpeed_t  g_orig_set_speed      = nullptr;
CtrltimerSetPaused_t g_orig_set_paused     = nullptr;
CtrltimerGetMode_t   g_orig_get_mode       = nullptr;
CtrltimerRecordEv_t  g_orig_record_event   = nullptr;
TacticsIssueOrder_t  g_orig_tactics_issue  = nullptr;

// Direct engine function typedefs
using SetBattleSeed_t  = void(__fastcall*)(void* objman, uint32_t seed);
using GetTrackState_t  = uint8_t*(__fastcall*)();
using CtrltimerTick_t  = void(__fastcall*)(void* ct, float real_dt, uint32_t arg3);
using IssueOrder_t     = int(__fastcall*)(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2);
using IssueBgOrder_t   = void(__fastcall*)(void* intereff);
using SerializeOrder_t = void(__fastcall*)(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2);
using ReplayEvent_t    = void(__fastcall*)(void* intereff, const void* data, uint32_t size);
using SerializePhase_t = void(__fastcall*)(void* intereff, uint8_t is_end_placement);
using PhaseFn_t        = uint8_t(__fastcall*)(void* intereff);
using InterfUpdate_t   = void(__fastcall*)(void* intereff, float dt);

// Thread-local capture/replay guards (sim runs on main thread)
thread_local bool     tl_capturing_order   = false;
thread_local bool     tl_capturing_phase   = false;
thread_local bool     tl_phase_is_end_plc  = false;
thread_local bool     tl_bg_capture_mode   = false;
thread_local bool     tl_in_lockstep_tick  = false;
thread_local uint32_t tl_last_dt1_hash     = 0;
thread_local bool     tl_got_dt1_hash      = false;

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
    if (hook::swap_vtable_slot(objman, rva::OBJMAN_VT_SIM_TICK_MARK,
                               reinterpret_cast<void*>(&Detour_ObjmanSimTickMark),
                               reinterpret_cast<void**>(&g_orig_sim_tick_mark))) {
        g_objman_vt_hooked.store(true);
        LOG_INFO("Hooked i_objman->vtable[0x220] (DT1 sim tick hash) on objman=%p", objman);
    }
}

int __fastcall Detour_CtrltimerGetMode(void* ct) {
    if (tl_bg_capture_mode) {
        return 1; // Force engine's 0x13FA0 to call 0x14520 (SerializeOrder)
    }
    if (tl_in_lockstep_tick) {
        return 0; // Don't re-record replayed events during lockstep execution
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

void __fastcall Detour_SetBattleSeed(void* objman, uint32_t seed) {
    ensure_objman_hooked(objman);
    uint32_t synced = 0;
    if (!coop::LockstepManager::instance().is_host() &&
        coop::LockstepManager::instance().has_synced_seed(synced)) {
        LOG_INFO("Client overriding DT1 battle_seed 0x%08X -> Host seed 0x%08X", seed, synced);
        seed = synced;
    } else {
        LOG_INFO("DT1 SetBattleSeed observed: 0x%08X (objman=%p)", seed, objman);
    }
    coop::LockstepManager::instance().on_battle_seed_observed(seed);
    auto orig = reinterpret_cast<SetBattleSeed_t>(g_hk_set_seed.trampoline);
    orig(objman, seed);
}

void run_empty_tick_no_sim(void* ct, uint32_t arg3) {
    // Runs i_ctrltimer::tick in DT3 replay path with EMPTY tick_slices -> ZERO ctrl_tick dispatched,
    // ZERO physics/AI/PRNG movement, while rendering & camera stay 100% smooth!
    auto orig = reinterpret_cast<CtrltimerTick_t>(g_hk_ctrltimer_tick.trampoline);
    auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
    uint8_t* ts = get_ts();
    uint8_t* ct_track_enabled = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x2A9);

    uint32_t saved_mode     = *reinterpret_cast<uint32_t*>(ts + 0x00);
    uint8_t  saved_active   = *reinterpret_cast<uint8_t*>(ts + 0x04);
    uint32_t saved_exp_hash = *reinterpret_cast<uint32_t*>(ts + 0x60);
    uint8_t  saved_has_frm  = *reinterpret_cast<uint8_t*>(ts + 0x64);
    uint8_t  saved_ct_flag  = *ct_track_enabled;
    uintptr_t saved_vec[3];
    memcpy(saved_vec, ts + 0x18, sizeof(saved_vec));

    uintptr_t empty_vec[3] = {0, 0, 0};
    *ct_track_enabled = 1;
    *reinterpret_cast<uint32_t*>(ts + 0x00) = 2;
    *reinterpret_cast<uint8_t*>(ts + 0x04)  = 1;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = 0;
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1;
    memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));

    tl_in_lockstep_tick = true;
    orig(ct, 0.0f, arg3);
    tl_in_lockstep_tick = false;

    memcpy(ts + 0x18, saved_vec, sizeof(saved_vec));
    *reinterpret_cast<uint32_t*>(ts + 0x00) = saved_mode;
    *reinterpret_cast<uint8_t*>(ts + 0x04)  = saved_active;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = saved_exp_hash;
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = saved_has_frm;
    *ct_track_enabled = saved_ct_flag;
}

void __fastcall Detour_CtrltimerTick(void* ct, float real_dt, uint32_t arg3) {
    auto orig = reinterpret_cast<CtrltimerTick_t>(g_hk_ctrltimer_tick.trampoline);
    ensure_ctrltimer_vt_hooked(ct);

    void* objman = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ct) + 0x60);
    ensure_objman_hooked(objman);

    auto& ls = coop::LockstepManager::instance();
    if (!ls.is_lockstep_active()) {
        auto snap = ls.get_hud_snapshot();
        if (snap.bridge_connected && snap.peer_connected) {
            // Peer is connected and loading into this battle: hold simulation at 0 ticks until both finish loading!
            run_empty_tick_no_sim(ct, arg3);
            return;
        }
        // Single-player / Offline: completely untouched behavior (+ passive DT1 hash diagnostics)
        tl_got_dt1_hash = false;
        orig(ct, real_dt, arg3);
        if (tl_got_dt1_hash) {
            ls.on_sp_diag_tick(tl_last_dt1_hash);
        }
        return;
    }

    // Co-op Lockstep Mode!
    coop::CommittedTurn turn;
    if (!ls.pop_next_turn(turn)) {
        // Between 50ms lockstep turns or waiting for peer: render-only frame with ZERO simulation ticks!
        run_empty_tick_no_sim(ct, arg3);
        return;
    }

    tl_in_lockstep_tick = true;

    // 1. Apply committed pause & speed state identically on both peers
    uint8_t* paused_ptr = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x298);
    *paused_ptr = turn.paused ? 1 : 0;
    if (g_orig_set_speed && turn.speed_x100 > 0) {
        g_last_sent_speed.store(turn.speed_x100);
        g_orig_set_speed(ct, static_cast<float>(turn.speed_x100) / 100.0f);
    }

    // 2. Inject all committed orders & phase events for this Turn via engine's OWN DT3 replay_event!
    if (g_adv_interf && g_intereff && !turn.events.empty()) {
        auto replay_fn = reinterpret_cast<ReplayEvent_t>(g_adv_interf + rva::INTERF_REPLAY_EVENT);
        for (const auto& ev : turn.events) {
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
                    LOG_INFO("Replaying DT3d phase/placement event (%zu bytes) on turn %u", ev.size(), turn.turn_id);
                    replay_fn(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()));
                } else {
                    replay_fn(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()));
                }
            }
        }
    }

    // 3. Drive base_main!0x93B0 using its native deterministic replay TickSlice path (with empty cam_data!)
    auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
    uint8_t* ts = get_ts();
    uint8_t* ct_track_enabled = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(ct) + 0x2A9);

    // Save TrackState fields we temporarily populate
    uint32_t saved_mode     = *reinterpret_cast<uint32_t*>(ts + 0x00);
    uint8_t  saved_active   = *reinterpret_cast<uint8_t*>(ts + 0x04);
    uint32_t saved_exp_hash = *reinterpret_cast<uint32_t*>(ts + 0x60);
    uint8_t  saved_has_frm  = *reinterpret_cast<uint8_t*>(ts + 0x64);
    uint8_t  saved_ct_flag  = *ct_track_enabled;
    uintptr_t saved_vec[3];
    memcpy(saved_vec, ts + 0x18, sizeof(saved_vec));

    TickSlice slice{};
    slice.phys_ms   = turn.paused ? 0 : turn.phys_ms;
    slice.visual_dt = turn.paused ? 0.0f : turn.visual_dt;
    slice.flags     = turn.paused ? (turn.tick_flags | 4u) : (turn.tick_flags & ~4u);

    // Point tick_slices vector to our stack slice (read-only in mode==2!)
    uintptr_t slice_vec[3] = {
        reinterpret_cast<uintptr_t>(&slice),
        reinterpret_cast<uintptr_t>(&slice + 1),
        reinterpret_cast<uintptr_t>(&slice + 1)
    };

    *ct_track_enabled = 1;
    *reinterpret_cast<uint32_t*>(ts + 0x00) = 2; // replay path -> executes exact TickSlice!
    *reinterpret_cast<uint8_t*>(ts + 0x04)  = 1;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = 0; // disable file-replay mismatch log spam
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1;
    memcpy(ts + 0x18, slice_vec, sizeof(slice_vec));

    tl_got_dt1_hash = false;
    orig(ct, slice.visual_dt, arg3);

    // Restore TrackState immediately so UI stays 100% live & interactive
    memcpy(ts + 0x18, saved_vec, sizeof(saved_vec));
    *reinterpret_cast<uint32_t*>(ts + 0x00) = saved_mode;
    *reinterpret_cast<uint8_t*>(ts + 0x04)  = saved_active;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = saved_exp_hash;
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = saved_has_frm;
    *ct_track_enabled = saved_ct_flag;

    tl_in_lockstep_tick = false;

    uint32_t sim_ms = g_sim_time_ms.fetch_add(slice.phys_ms) + slice.phys_ms;
    uint32_t dt1_hash = tl_got_dt1_hash ? tl_last_dt1_hash : 0;
    ls.on_turn_executed(turn.turn_id, dt1_hash, sim_ms);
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

void __fastcall Detour_InterfUpdate(void* intereff, float dt) {
    if (g_intereff != intereff) {
        g_intereff = intereff;
        LOG_INFO("Captured i_intereff=%p on Frame-1 update", intereff);
        ensure_tactics_vt_hooked(intereff);
        void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
        ensure_ctrltimer_vt_hooked(ct);
        coop::LockstepManager::instance().on_battle_loaded();
    }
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
    HMODULE h_opgame = GetModuleHandleA("adv_opgame.codelib");

    g_base_shell = reinterpret_cast<uintptr_t>(h_shell);
    g_base_main  = reinterpret_cast<uintptr_t>(h_main);
    g_adv_interf = reinterpret_cast<uintptr_t>(h_interf);

    out_is_tacgame = (h_interf != nullptr);

    LOG_INFO("Loaded modules: base_shell=%p base_main=%p adv_interf=%p adv_opgame=%p -> mode=%s",
             h_shell, h_main, h_interf, h_opgame, out_is_tacgame ? "TACGAME" : "OPGAME");

    bool ok = true;
    if (h_shell) {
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
    if (h_main && out_is_tacgame) {
        ok &= hook::install_inline(
            g_hk_ctrltimer_tick,
            reinterpret_cast<void*>(g_base_main + rva::MAIN_CTRLTIMER_TICK),
            reinterpret_cast<void*>(&Detour_CtrltimerTick), 14);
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
    hook::remove_inline(g_hk_interf_update);
    hook::remove_inline(g_hk_start_battle);
    hook::remove_inline(g_hk_end_placement);
    hook::remove_inline(g_hk_issue_bg_order);
    hook::remove_inline(g_hk_issue_order);
    hook::remove_inline(g_hk_ctrltimer_tick);
    hook::remove_inline(g_hk_set_seed);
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
