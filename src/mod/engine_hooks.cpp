#include "engine_hooks.h"
#include "lockstep.h"
#include "diag_capture.h"
#include "overlay.h"
#include "place_sync.h"
#include "local_rng.h"
#include "approx_math.h"
#include "smooth_units.h"
#include "tree_order.h"
#include "smoke_sync.h"
#include "aircraft_order.h"
#include "track_belt.h"
#include "shared_camera.h"
#include "clean_memory.h"
#include "plugin_host.h"
#include "../common/azcf_opts.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>
#include <cstring>
#include <cmath>
#include <fstream>
#include <atomic>
#include <string>
#include <thread>
#include <mutex>
#include <map>
#include <set>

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
uintptr_t g_basic_game  = 0;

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
    { // Two vehicles about to collide: the bigger one keeps going, and within 20% the one at the higher ADDRESS does
      // (cmp rdi,rbx; seta al -> compare creation ids, then share the epilogue at 0x04D258)
        0x04D263, 11,
        { 0x48,0x3B,0xFB, 0x0F,0x97,0xC0, 0x48,0x8B,0x5C,0x24,0x30 },
        { 0x8B,0x47,0x70, 0x3B,0x43,0x70, 0x0F,0x97,0xC0, 0xEB,0xEA },
        {}, false, "adv_physic+0x04D263 (which vehicle gives way)"
    },
    // Gameplay decisions the engine takes from the distance to the LOCAL camera, which differs between the two PCs.
    { // climbing into a vehicle: over 1000 m away the soldier skips the animation -> always animate
        0x0D17D2, 9, { 0x0F,0x2F,0x05,0x8F,0x6A,0x0F,0x00, 0x76,0x13 }, { 0x0F,0x2F,0x05,0x8F,0x6A,0x0F,0x00, 0xEB,0x13 },
        {}, false, "adv_physic+0x0D17D2 (boarding ignores the camera)"
    },
    { // climbing out: over 1000 m away the soldier is put on the ground at once -> always animate
        0x0D2D10, 9, { 0x0F,0x2F,0x05,0x51,0x55,0x0F,0x00, 0x76,0x13 }, { 0x0F,0x2F,0x05,0x51,0x55,0x0F,0x00, 0xEB,0x13 },
        {}, false, "adv_physic+0x0D2D10 (dismounting ignores the camera)"
    },
    // Aircraft beyond the map edge go home or leave only when the camera is over 3000 m away -> always treat it as far.
    {
        0x15F6A3, 9, { 0x0F,0x2F,0x05,0xFE,0x8B,0x06,0x00, 0x77,0x1D }, { 0x0F,0x2F,0x05,0xFE,0x8B,0x06,0x00, 0xEB,0x1D },
        {}, false, "adv_physic+0x15F6A3 (aircraft at base ignores the camera)"
    },
    {
        0x15FA6E, 9, { 0x0F,0x2F,0x05,0x33,0x88,0x06,0x00, 0x76,0x08 }, { 0x0F,0x2F,0x05,0x33,0x88,0x06,0x00, 0x90,0x90 },
        {}, false, "adv_physic+0x15FA6E (aircraft presence ignores the camera)"
    },
    {
        0x161125, 9, { 0x0F,0x2F,0x05,0x7C,0x71,0x06,0x00, 0x77,0x18 }, { 0x0F,0x2F,0x05,0x7C,0x71,0x06,0x00, 0xEB,0x18 },
        {}, false, "adv_physic+0x161125 (aircraft going home ignores the camera)"
    },
    {
        0x1612BE, 13, { 0x0F,0x2F,0x05,0xE3,0x6F,0x06,0x00, 0x0F,0x87,0xCA,0x01,0x00,0x00 },
        { 0x0F,0x2F,0x05,0xE3,0x6F,0x06,0x00, 0x90,0xE9,0xCA,0x01,0x00,0x00 },
        {}, false, "adv_physic+0x1612BE (aircraft leaving ignores the camera)"
    },
};

uintptr_t g_adv_physic = 0;

void apply_physic_ptrhash_patches(uintptr_t base) {
    if (!base) return;
    g_adv_physic = base;
    for (auto& p : g_physic_ptrhash_patches) {
        if (p.applied) continue;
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
            LOG_INFO("Applied co-op determinism patch: %s", p.label);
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

// While a battle loads, adv_game+0x14C98F restores a saved squad layout (config\\tacplc_image.cfgpack) and skips automatic
// placement if that works. The file is left over from an earlier battle and only the opgame menu clears it, so one PC can
// have it and the other not. Co-op always places automatically: `call [rdx+0x290]` -> `xor eax,eax` ("nothing restored").
// The layout sent at battle start goes through another call site and is not affected.
constexpr uintptr_t GAME_SAVED_LAYOUT_CALL = 0x14C98F;
const uint8_t SAVED_LAYOUT_CALL[8]    = { 0xFF,0x92,0x90,0x02,0x00,0x00, 0x84,0xC0 };
const uint8_t SAVED_LAYOUT_SKIPPED[8] = { 0x31,0xC0,0x90,0x90,0x90,0x90, 0x84,0xC0 };
uint8_t* g_saved_layout_patch = nullptr;

bool swap_code(uint8_t* dst, const uint8_t (&from)[8], const uint8_t (&to)[8]) {
    DWORD old_prot = 0;
    if (memcmp(dst, from, 8) != 0 || !VirtualProtect(dst, 8, PAGE_EXECUTE_READWRITE, &old_prot)) return false;
    memcpy(dst, to, 8);
    VirtualProtect(dst, 8, old_prot, &old_prot);
    FlushInstructionCache(GetCurrentProcess(), dst, 8);
    return true;
}

void ignore_saved_layout() {
    HMODULE game = GetModuleHandleA("adv_game.codelib");
    if (g_saved_layout_patch || !game) return;
    uint8_t* dst = reinterpret_cast<uint8_t*>(game) + GAME_SAVED_LAYOUT_CALL;
    if (swap_code(dst, SAVED_LAYOUT_CALL, SAVED_LAYOUT_SKIPPED)) g_saved_layout_patch = dst;
    LOG_INFO("Leftover squad layouts are ignored in co-op: %s", g_saved_layout_patch ? "on" : "OFF (byte mismatch)");
}

void restore_saved_layout() {
    if (g_saved_layout_patch) swap_code(g_saved_layout_patch, SAVED_LAYOUT_SKIPPED, SAVED_LAYOUT_CALL);
    g_saved_layout_patch = nullptr;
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
hook::InlineHook g_hk_interf_ui_timer;
hook::InlineHook g_hk_pileff_tick;
hook::InlineHook g_hk_animch_update;
hook::InlineHook g_hk_hider_tick;
hook::InlineHook g_hk_fader_tick;
hook::InlineHook g_hk_cursor_thunk;
hook::InlineHook g_hk_camera_tick;
hook::InlineHook g_hk_mapeff_tick;
hook::InlineHook g_hk_order_paths;
hook::InlineHook g_hk_input_tick;
hook::InlineHook g_hk_audio_on_activate;
hook::InlineHook g_hk_audio_tick;
hook::InlineHook g_hk_human_voice_tick;
hook::InlineHook g_hk_squad_voice_tick;
hook::InlineHook g_hk_vehicle_wheel_fx;
hook::InlineHook g_hk_wheel_dust;
hook::InlineHook g_hk_human_sway_tick;

// Per-soldier local cosmetic RNG for adv_physic!0x0BC9D0 (soldier voice barks) so audio
// culling / focus / camera distance / WAV duration never mutates the simulation LCG (+0x4BB0)!
SRWLOCK g_voice_lcg_lock = SRWLOCK_INIT;
std::unordered_map<uintptr_t, uint32_t> g_voice_lcg_map;
// Local cosmetic RNG for adv_game!0x06F820 (squad voice banter) so camera-distance audio gating
// (i_audioman->vt[0xC0]) never mutates i_divisions's simulation LCG (+0x0308)!
uint32_t g_squad_voice_lcg = 0;
bool     g_squad_voice_lcg_init = false;

// Smooth native-FPS wall-clock dt for camera, 2D map, and mouse/input (decoupled from lockstep sim dt!)
std::atomic<float>    g_real_render_dt{0.016667f};
std::atomic<bool>     g_battle_phase_started{false};
std::atomic<uint32_t> g_battle_seed_cached{0};
std::atomic<bool>     g_is_tacgame{false};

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
using InterfUpdate_t    = void(__fastcall*)(void* intereff, float dt);
using InterfUiTimer_t   = void(__fastcall*)(void* intereff, float dt, uint8_t force);
using PileffTick_t      = void(__fastcall*)(void* pileff, void* tick_ev);
using AnimchUpdate_t    = void(__fastcall*)(void* animch, float dt);
using FloatTick_t       = void(__fastcall*)(void* self, float dt);
using AudioActivate_t   = void(__fastcall*)(void* audioman, uint8_t active);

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
void begin_track_frame(bool had_turn);
coop::CommittedTurn   g_pending_turn;
TickSlice             g_active_slice{};
std::atomic<bool>     g_outer_lockstep_armed{false};
std::atomic<bool>     g_sp_fallback_permanent{false};

std::atomic<bool> g_objman_vt_hooked{false};
std::atomic<bool> g_ct_vt_hooked{false};
std::atomic<bool> g_tac_vt_hooked{false};
std::atomic<uint32_t> g_sim_time_ms{0};
std::atomic<uint16_t> g_last_ui_speed{100};

// Out-of-band diegetic co-op scene (populated on main thread in Detour_InterfUpdate, read by overlay)
std::mutex     g_diegetic_mtx;
DiegeticScene  g_diegetic_scene;
uint64_t       g_last_presence_send_ms = 0;
bool           g_alt_lmb_prev = false;
bool           g_alt_rmb_prev = false;
bool           g_alt_mid_prev = false;
bool           g_alt_t_prev   = false;
double         g_sp_last_sim_time = -1.0;
uint32_t       g_sp_pending_phys_ms = 0;
thread_local uint32_t tl_coop_plugin_ms = 0;
bool           g_diag_logged_cam = false;
static bool ends_with_user_opts(const char* path) {
    if (!path) return false;
    const char* suffix = "user_opts.cfgpack";
    size_t plen = strlen(path);
    size_t slen = strlen(suffix);
    if (plen < slen) return false;
    return _stricmp(path + plen - slen, suffix) == 0;
}

static std::string resolve_active_user_opts_relpath() {
    std::string profile_id = "cloud";
    std::ifstream f("users\\profiles\\cur_profile.engcfg");
    if (f) {
        std::string line;
        while (std::getline(f, line)) {
            auto pos = line.find("cur_id");
            if (pos == std::string::npos) continue;
            auto eq = line.find('=', pos);
            if (eq == std::string::npos) continue;
            std::string val = line.substr(eq + 1);
            auto sc = val.find(';');
            if (sc != std::string::npos) val.resize(sc);
            size_t b = 0;
            while (b < val.size() && (val[b] == ' ' || val[b] == '\t' || val[b] == '\r' || val[b] == '\n')) ++b;
            size_t e = val.size();
            while (e > b && (val[e - 1] == ' ' || val[e - 1] == '\t' || val[e - 1] == '\r' || val[e - 1] == '\n')) --e;
            if (e > b) { profile_id = val.substr(b, e - b); break; }
        }
    }
    std::string cand = "users\\profiles\\" + profile_id + "\\user_opts.cfgpack";
    if (GetFileAttributesA(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
    return "users\\profiles\\cloud\\user_opts.cfgpack";
}

static int seh_patch_inmemory_user_opts(void* objman, const char* rel_path, const proto::SimOptsPayload* opts,
                                        int* out_found, uint32_t* out_changed_mask, uint32_t* out_old_vals) {
    int patched = 0;
    int found = 0;
    int missing = 0;
    __try {
        if (!objman || !rel_path || !opts || opts->valid_mask == 0) return 0;
        auto om_vt = *reinterpret_cast<void***>(objman);
        using GetFs_t = void*(__fastcall*)(void*);
        void* fs = reinterpret_cast<GetFs_t>(om_vt[0x100 / 8])(objman);
        if (!fs) return 0;
        auto fs_vt = *reinterpret_cast<void***>(fs);
        using OpenCfg_t = void*(__fastcall*)(void*, const char*, uint8_t, uint32_t, uint8_t);
        void* cb = reinterpret_cast<OpenCfg_t>(fs_vt[0xE8 / 8])(fs, rel_path, 1, 0, 0);
        if (!cb) return 0;
        uint8_t* data = *reinterpret_cast<uint8_t**>(reinterpret_cast<uintptr_t>(cb) + 0x08);
        uint32_t sz   = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(cb) + 0x10);
        if (!data || sz < 0x40 || sz > 4 * 1024 * 1024) return 0;
        if (memcmp(data, "AZCF", 4) != 0) return 0;

        DWORD old_prot = 0;
        bool prot_changed = (VirtualProtect(data, sz, PAGE_WRITECOPY, &old_prot) != 0);
        patched = gtmf::azcf::patch_sim_opts_in_buffer(
            data, sz, opts, &found, &missing, out_changed_mask, out_old_vals);
        if (prot_changed) {
            DWORD dummy = 0;
            VirtualProtect(data, sz, old_prot, &dummy);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    if (out_found) *out_found = found;
    return patched;
}

using EnvGetBool_t = uint8_t(__fastcall*)(void* env);
EnvGetBool_t g_orig_EnvGetBlood     = nullptr;
EnvGetBool_t g_orig_EnvGetPopTurret = nullptr;
std::atomic<int> g_override_blood{-1};      // -1 = use local, 0/1 = Host synced value
std::atomic<int> g_override_pop_turret{-1}; // -1 = use local, 0/1 = Host synced value
// "Horizon range" also sets how far units SEE (weather sight distance, i_target), and i_env caches it at startup,
// before the in-memory user_opts patch. Without this the Client kept its own sight range.
using EnvGetInt_t = int(__fastcall*)(void* env);
EnvGetInt_t g_orig_EnvGetHorizon = nullptr;
std::atomic<int> g_override_horizon{-1};    // -1 = use local, else Host synced value

uint8_t __fastcall Detour_EnvGetBlood(void* env) {
    int ov = g_override_blood.load();
    if (ov >= 0 && g_is_tacgame.load() && !coop::LockstepManager::instance().is_host()) {
        return static_cast<uint8_t>(ov != 0 ? 1 : 0);
    }
    return g_orig_EnvGetBlood ? g_orig_EnvGetBlood(env) : 0;
}

uint8_t __fastcall Detour_EnvGetPopTurret(void* env) {
    int ov = g_override_pop_turret.load();
    if (ov >= 0 && g_is_tacgame.load() && !coop::LockstepManager::instance().is_host()) {
        return static_cast<uint8_t>(ov != 0 ? 1 : 0);
    }
    return g_orig_EnvGetPopTurret ? g_orig_EnvGetPopTurret(env) : 0;
}

int __fastcall Detour_EnvGetHorizon(void* env) {
    int ov = g_override_horizon.load();
    if (env && ov >= 0 && g_is_tacgame.load() && !coop::LockstepManager::instance().is_host()) {
        int v = ov + *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(env) + rva::ENV_OFF_HORIZON_SHIFT);
        return v < 0 ? 0 : (v > 3 ? 3 : v);
    }
    return g_orig_EnvGetHorizon ? g_orig_EnvGetHorizon(env) : 0;
}

void hook_env_pop_turret_vtable(uintptr_t base_main) {
    if (!base_main || g_orig_EnvGetPopTurret) return;
    auto** vt = reinterpret_cast<void**>(base_main + rva::MAIN_ENV_VTABLE);
    void* expected_blood = reinterpret_cast<void*>(base_main + rva::MAIN_ENV_GET_BLOOD);
    void* expected_pop   = reinterpret_cast<void*>(base_main + rva::MAIN_ENV_GET_POP_TURRET);
    if (vt[rva::ENV_VT_GET_BLOOD / 8] != expected_blood ||
        vt[rva::ENV_VT_GET_POP_TURRET / 8] != expected_pop ||
        vt[rva::ENV_VT_GET_HORIZON / 8] != reinterpret_cast<void*>(base_main + rva::MAIN_ENV_GET_HORIZON)) {
        LOG_WARN("Skipped i_env vtable hook: signature mismatch");
        return;
    }
    DWORD old_prot = 0;
    void** slot_blood = &vt[rva::ENV_VT_GET_BLOOD / 8];
    void** slot_pop   = &vt[rva::ENV_VT_GET_POP_TURRET / 8];
    void** slot_horizon = &vt[rva::ENV_VT_GET_HORIZON / 8];
    if (VirtualProtect(slot_blood, 3 * sizeof(void*), PAGE_READWRITE, &old_prot)) {
        g_orig_EnvGetHorizon   = reinterpret_cast<EnvGetInt_t>(*slot_horizon);
        *slot_horizon = reinterpret_cast<void*>(&Detour_EnvGetHorizon);
        g_orig_EnvGetBlood     = reinterpret_cast<EnvGetBool_t>(*slot_blood);
        g_orig_EnvGetPopTurret = reinterpret_cast<EnvGetBool_t>(*slot_pop);
        *slot_blood = reinterpret_cast<void*>(&Detour_EnvGetBlood);
        *slot_pop   = reinterpret_cast<void*>(&Detour_EnvGetPopTurret);
        VirtualProtect(slot_blood, 3 * sizeof(void*), old_prot, &old_prot);
        LOG_INFO("Hooked i_env vtable (+0x20 get_blood, +0x28 get_pop_turret, +0x30 get_horizon) for early Client sim-opt parity");
    }
}

void unhook_env_pop_turret_vtable(uintptr_t base_main) {
    if (!base_main || !g_orig_EnvGetPopTurret) return;
    auto** vt = reinterpret_cast<void**>(base_main + rva::MAIN_ENV_VTABLE);
    void** slot_blood = &vt[rva::ENV_VT_GET_BLOOD / 8];
    void** slot_pop   = &vt[rva::ENV_VT_GET_POP_TURRET / 8];
    DWORD old_prot = 0;
    if (VirtualProtect(slot_blood, 3 * sizeof(void*), PAGE_READWRITE, &old_prot)) {
        if (g_orig_EnvGetHorizon) vt[rva::ENV_VT_GET_HORIZON / 8] = reinterpret_cast<void*>(g_orig_EnvGetHorizon);
        if (g_orig_EnvGetBlood) *slot_blood = reinterpret_cast<void*>(g_orig_EnvGetBlood);
        *slot_pop = reinterpret_cast<void*>(g_orig_EnvGetPopTurret);
        VirtualProtect(slot_blood, 3 * sizeof(void*), old_prot, &old_prot);
    }
    g_orig_EnvGetBlood = nullptr;
    g_orig_EnvGetPopTurret = nullptr;
    g_override_blood.store(-1);
    g_override_pop_turret.store(-1);
    g_orig_EnvGetHorizon = nullptr;
    g_override_horizon.store(-1);
}

std::atomic<bool> g_audio_activate_ensured{false};
std::atomic<bool> g_audio_mute_blocked_logged{false};
std::atomic<bool> g_audio_diag_init_logged{false};
std::atomic<bool> g_audio_diag_faded_logged{false};
std::atomic<bool> g_audio_diag_battle_logged{false};

struct AudioDiagState {
    uint8_t  initialized;
    uint8_t  is_active;
    uint8_t  first_tick_done;
    uint8_t  sound_enabled;
    float    global_vol;
    float    fade_rate;
    float    fade_cur;
    uint32_t voices;
    void*    xaudio2;
};

static bool seh_read_audioman_state(void* audioman, AudioDiagState* out) {
    if (!audioman || !out) return false;
    __try {
        auto* b = reinterpret_cast<const uint8_t*>(audioman);
        out->initialized     = b[0x270];
        out->is_active       = b[0x271];
        out->first_tick_done = b[0x272];
        out->sound_enabled   = b[0x26C];
        out->global_vol      = *reinterpret_cast<const float*>(b + 0x220);
        out->fade_rate       = *reinterpret_cast<const float*>(b + 0x250);
        out->fade_cur        = *reinterpret_cast<const float*>(b + 0x254);
        out->voices          = *reinterpret_cast<const uint32_t*>(b + 0x2CC);
        out->xaudio2         = *reinterpret_cast<void* const*>(b + 0x1B8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileA_t g_orig_ShellCreateFileA = nullptr;
CreateFileA_t g_orig_MainCreateFileA  = nullptr;
std::atomic<bool> g_logged_opts_redirect{false};

HANDLE WINAPI Detour_CreateFileA_Impl(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                                      LPSECURITY_ATTRIBUTES lpSec, DWORD dwDisp, DWORD dwFlags, HANDLE hTpl,
                                      CreateFileA_t orig_fn) {
    if (g_is_tacgame.load() && lpFileName && (dwDesiredAccess & GENERIC_WRITE) == 0 && ends_with_user_opts(lpFileName)) {
        char ov[MAX_PATH] = {};
        if (GetEnvironmentVariableA("GTMF_COOP_USER_OPTS_OVERRIDE", ov, sizeof(ov)) > 0 && ov[0] &&
            GetFileAttributesA(ov) != INVALID_FILE_ATTRIBUTES) {
            if (!g_logged_opts_redirect.exchange(true)) {
                LOG_INFO("Redirected Client user_opts.cfgpack read ('%s' -> '%s')", lpFileName, ov);
            }
            lpFileName = ov;
        }
    }
    return orig_fn
        ? orig_fn(lpFileName, dwDesiredAccess, dwShareMode, lpSec, dwDisp, dwFlags, hTpl)
        : ::CreateFileA(lpFileName, dwDesiredAccess, dwShareMode, lpSec, dwDisp, dwFlags, hTpl);
}

HANDLE WINAPI Detour_ShellCreateFileA(LPCSTR fn, DWORD acc, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE tpl) {
    return Detour_CreateFileA_Impl(fn, acc, sh, sa, disp, fl, tpl, g_orig_ShellCreateFileA);
}

HANDLE WINAPI Detour_MainCreateFileA(LPCSTR fn, DWORD acc, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE tpl) {
    return Detour_CreateFileA_Impl(fn, acc, sh, sa, disp, fl, tpl, g_orig_MainCreateFileA);
}

// SEH-guarded plain-C engine readers (zero C++ unwind objects inside __try!)
static bool seh_read_camera_and_map(void* intereff, float out_vp[16], float out_eye[3], bool* out_map_open) {
    __try {
        auto base = reinterpret_cast<uintptr_t>(intereff);
        void* cam = *reinterpret_cast<void**>(base + rva::INTERF_OFF_CAMERA);
        if (!cam) return false;
        auto cam_vt = *reinterpret_cast<void***>(cam);
        using GetVec_t = const float*(__fastcall*)(void*);
        auto get_eye = reinterpret_cast<GetVec_t>(cam_vt[0x28 / 8]);
        auto get_vp  = reinterpret_cast<GetVec_t>(cam_vt[0x90 / 8]);
        const float* eye = get_eye(cam);
        const float* vp  = get_vp(cam);
        if (!eye || !vp) return false;
        memcpy(out_eye, eye, 3 * sizeof(float));
        memcpy(out_vp, vp, 16 * sizeof(float));

        *out_map_open = false;
        void* mapeff = *reinterpret_cast<void**>(base + rva::INTERF_OFF_MAPEFF);
        if (mapeff) {
            auto map_vt = *reinterpret_cast<void***>(mapeff);
            using IsMap_t = uint8_t(__fastcall*)(void*);
            auto is_map = reinterpret_cast<IsMap_t>(map_vt[0x20 / 8]);
            *out_map_open = (is_map(mapeff) != 0);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool seh_get_ground_height(void* intereff, float wx, float wz, float* out_y) {
    __try {
        void* land = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_LANDBASE);
        if (!land) return false;
        auto vt = *reinterpret_cast<void***>(land);
        using GetH_t = float(__fastcall*)(void*, const float*);
        auto get_h = reinterpret_cast<GetH_t>(vt[0xB0 / 8]);
        float pt[4] = {wx, 0.0f, wz, 0.0f};
        *out_y = get_h(land, pt);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint32_t seh_read_selected_obj_ids(void* intereff, uint32_t* out_ids, uint32_t max_count) {
    __try {
        void* sel = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_SELECT);
        if (!sel) return 0;
        auto vt = *reinterpret_cast<void***>(sel);
        using GetArr_t = void*(__fastcall*)(void*);
        uint32_t out_n = 0;

        // 1. i_select->vt[0x100]() -> UnitPtrArray* of i_object*
        auto get_units = reinterpret_cast<GetArr_t>(vt[0x100 / 8]);
        void* arr = get_units(sel);
        if (arr) {
            void* const* ptrs = *reinterpret_cast<void* const* const*>(arr);
            uint32_t cnt = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(arr) + 0x0C);
            if (ptrs && cnt > 0 && cnt < 4096) {
                for (uint32_t i = 0; i < cnt && out_n < max_count; ++i) {
                    void* obj = ptrs[i];
                    if (!obj) continue;
                    uint32_t oid = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(obj) + 0x70);
                    if (oid) out_ids[out_n++] = oid;
                }
            }
        }
        // 2. Fallback: i_select->vt[0xF8]() -> HandleArray* of uint32_t division handles -> div_unit -> phys_obj
        if (out_n == 0) {
            auto get_handles = reinterpret_cast<GetArr_t>(vt[0xF8 / 8]);
            void* harr = get_handles(sel);
            void* divs = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_DIVISIONS);
            if (harr && divs) {
                const uint32_t* hptr = *reinterpret_cast<const uint32_t* const*>(harr);
                uint32_t hcnt = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(harr) + 0x0C);
                if (hptr && hcnt > 0 && hcnt < 4096) {
                    auto div_vt = *reinterpret_cast<void***>(divs);
                    using GetDivUnit_t = void*(__fastcall*)(void*, uint32_t);
                    auto get_du = reinterpret_cast<GetDivUnit_t>(div_vt[0x58 / 8]);
                    for (uint32_t i = 0; i < hcnt && out_n < max_count; ++i) {
                        void* du = get_du(divs, hptr[i]);
                        if (!du) continue;
                        auto du_addr = reinterpret_cast<uintptr_t>(du);
                        void* phys = *reinterpret_cast<void**>(du_addr + 0x40);
                        if (!phys) phys = *reinterpret_cast<void**>(du_addr + 0x3B0);
                        if (!phys) continue;
                        uint32_t oid = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(phys) + 0x70);
                        if (oid) out_ids[out_n++] = oid;
                    }
                }
            }
        }
        // 3. Fallback: primary selected object via i_select->vt[0x48]()
        if (out_n == 0) {
            auto get_one = reinterpret_cast<GetArr_t>(vt[0x48 / 8]);
            void* obj = get_one(sel);
            if (obj) {
                uint32_t oid = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(obj) + 0x70);
                if (oid) out_ids[out_n++] = oid;
            }
        }
        return out_n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static uint32_t seh_read_unit_ptr_array_ids(void* units_arr, uint32_t* out_ids, uint32_t max_count) {
    __try {
        if (!units_arr) return 0;
        void* const* ptrs = *reinterpret_cast<void* const* const*>(units_arr);
        uint32_t cnt = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(units_arr) + 0x0C);
        if (!ptrs || cnt == 0 || cnt > 4096) return 0;
        uint32_t out_n = 0;
        for (uint32_t i = 0; i < cnt && out_n < max_count; ++i) {
            void* obj = ptrs[i];
            if (!obj) continue;
            uint32_t oid = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(obj) + 0x70);
            if (oid) out_ids[out_n++] = oid;
        }
        return out_n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static bool seh_resolve_obj_pos(void* intereff, uint32_t obj_id, float out_pos[3]) {
    __try {
        if (!obj_id) return false;
        void* objman = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + 0x60);
        if (!objman) objman = g_objman;
        if (!objman) return false;
        auto om_vt = *reinterpret_cast<void***>(objman);
        // i_objman->vt[0x178](uint32_t obj_id) -> i_object* (verified in ReplayEvent 0x14C9F)
        using FindObj_t = void*(__fastcall*)(void*, uint32_t);
        auto find_obj = reinterpret_cast<FindObj_t>(om_vt[0x178 / 8]);
        void* obj = find_obj(objman, obj_id);
        if (!obj) return false;
        auto ovt = *reinterpret_cast<void***>(obj);
        // i_object->vt[0x58]() -> const float* world_pos (x, y, z, w)
        using GetPos_t = const float*(__fastcall*)(void*);
        auto get_pos = reinterpret_cast<GetPos_t>(ovt[0x58 / 8]);
        const float* p = get_pos(obj);
        if (!p) return false;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
        // Sanity reject (0,0,0) unplaced/dead objects
        if (fabsf(p[0]) < 0.01f && fabsf(p[1]) < 0.01f && fabsf(p[2]) < 0.01f) return false;
        out_pos[0] = p[0];
        out_pos[1] = p[1];
        out_pos[2] = p[2];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool invert_mat4(const float m[16], float invOut[16]) {
    float inv[16];
    inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];

    inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];

    inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
    inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
    inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];

    inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
    inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
    inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (fabsf(det) < 1e-12f) return false;
    float inv_det = 1.0f / det;
    for (int i = 0; i < 16; ++i) invOut[i] = inv[i] * inv_det;
    return true;
}

static bool raycast_ndc_to_terrain(void* intereff, const float vp[16], const float inv_vp[16],
                                   const float eye[3], float ndc_x, float ndc_y, float out_hit[3]) {
    auto unproj = [&](float nz, float p[3]) -> bool {
        float x = ndc_x*inv_vp[0] + ndc_y*inv_vp[4] + nz*inv_vp[8]  + inv_vp[12];
        float y = ndc_x*inv_vp[1] + ndc_y*inv_vp[5] + nz*inv_vp[9]  + inv_vp[13];
        float z = ndc_x*inv_vp[2] + ndc_y*inv_vp[6] + nz*inv_vp[10] + inv_vp[14];
        float w = ndc_x*inv_vp[3] + ndc_y*inv_vp[7] + nz*inv_vp[11] + inv_vp[15];
        if (fabsf(w) < 1e-8f) return false;
        p[0] = x / w; p[1] = y / w; p[2] = z / w;
        return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
    };
    float pa[3], pb[3];
    if (!unproj(0.05f, pa) || !unproj(0.95f, pb)) return false;

    // Auto-detect Standard-Z vs Reversed-Z AND Perspective vs Orthographic 2D Map:
    // In perspective, view-space depth cw increases along the forward viewing ray;
    // in top-down orthographic map, the near plane is higher (larger y) than the far plane!
    auto clip_w = [&](const float p[3]) -> float {
        return p[0]*vp[3] + p[1]*vp[7] + p[2]*vp[11] + vp[15];
    };
    float cwa = clip_w(pa), cwb = clip_w(pb);
    bool swap_ab = false;
    if (fabsf(cwb - cwa) > 1e-3f) {
        if (cwb < cwa) swap_ab = true;
    } else {
        if (pa[1] < pb[1]) swap_ab = true;
    }
    const float* p0 = swap_ab ? pb : pa;
    const float* p1 = swap_ab ? pa : pb;

    float dx = p1[0] - p0[0], dy = p1[1] - p0[1], dz = p1[2] - p0[2];
    float len = sqrtf(dx*dx + dy*dy + dz*dz);
    if (len < 1e-4f) return false;
    dx /= len; dy /= len; dz /= len;

    // For perspective cameras, starting directly from eye avoids any near-plane precision loss
    float orig[3] = {p0[0], p0[1], p0[2]};
    if (fabsf(cwb - cwa) > 1e-3f) {
        orig[0] = eye[0]; orig[1] = eye[1]; orig[2] = eye[2];
    }

    // Adaptive raymarch against i_landbase terrain height (exact in both 3D camera & 2D top-down map!)
    float prev_t = 0.0f;
    float prev_diff = 1.0f;
    float t = 1.0f;
    for (int i = 0; i < 96 && t <= 8000.0f; ++i) {
        float wx = orig[0] + dx * t;
        float wy = orig[1] + dy * t;
        float wz = orig[2] + dz * t;
        float gy = 0.0f;
        if (!seh_get_ground_height(intereff, wx, wz, &gy)) return false;
        float diff = wy - gy;
        if (i > 0 && diff <= 0.0f && prev_diff >= 0.0f) {
            float lo = prev_t, hi = t;
            for (int b = 0; b < 12; ++b) {
                float mid = 0.5f * (lo + hi);
                float mx = orig[0] + dx * mid;
                float my = orig[1] + dy * mid;
                float mz = orig[2] + dz * mid;
                float mgy = gy;
                seh_get_ground_height(intereff, mx, mz, &mgy);
                if (my - mgy > 0.0f) lo = mid; else hi = mid;
            }
            float ht = 0.5f * (lo + hi);
            out_hit[0] = orig[0] + dx * ht;
            out_hit[2] = orig[2] + dz * ht;
            float final_gy = orig[1] + dy * ht;
            seh_get_ground_height(intereff, out_hit[0], out_hit[2], &final_gy);
            out_hit[1] = final_gy;
            return true;
        }
        prev_t = t;
        prev_diff = diff;
        t += (t < 100.0f) ? 8.0f : (t < 600.0f ? 25.0f : 90.0f);
    }
    // Fallback if camera looks above horizon: project 400m ahead onto terrain
    out_hit[0] = orig[0] + dx * 400.0f;
    out_hit[2] = orig[2] + dz * 400.0f;
    float gy = orig[1];
    seh_get_ground_height(intereff, out_hit[0], out_hit[2], &gy);
    out_hit[1] = gy;
    return true;
}

static HWND get_real_fg_hwnd();

static void update_diegetic_coop_scene(void* intereff, HWND hwnd) {
    auto& ls = coop::LockstepManager::instance();
    bool lockstep_on = ls.is_lockstep_active();

    float vp[16] = {}, eye[3] = {};
    bool map_open = false;
    if (!seh_read_camera_and_map(intereff, vp, eye, &map_open)) return;

    float inv_vp[16] = {};
    bool has_inv = invert_mat4(vp, inv_vp);
    float look[3] = {eye[0], eye[1], eye[2]};
    if (has_inv) {
        raycast_ndc_to_terrain(intereff, vp, inv_vp, eye, 0.0f, 0.0f, look);
    }

    // Notify attached gameplay plugins on main UI/sim thread
    bool win_focused = (hwnd && get_real_fg_hwnd() == hwnd);
    plugin_host::notify_frame_update(intereff, g_battle_phase_started.load(), lockstep_on,
                                     overlay::is_menu_open(), win_focused);

    if (!lockstep_on) {
        // Offline Single-Player: publish camera view_proj only (for attached plugin 3D overlays)
        DiegeticScene scene;
        scene.valid = true;
        scene.local_map_open = map_open;
        memcpy(scene.view_proj, vp, sizeof(vp));
        memcpy(scene.local_eye, eye, sizeof(eye));
        memcpy(scene.local_look, look, sizeof(look));
        std::lock_guard<std::mutex> lk(g_diegetic_mtx);
        g_diegetic_scene = std::move(scene);
        return;
    }

    uint32_t sel_handles[proto::MAX_SYNC_HANDLES] = {};
    uint32_t sel_count = seh_read_selected_obj_ids(intereff, sel_handles, proto::MAX_SYNC_HANDLES);

    if (!g_diag_logged_cam) {
        g_diag_logged_cam = true;
        float upos[3] = {};
        bool uok = (sel_count > 0) && seh_resolve_obj_pos(intereff, sel_handles[0], upos);
        LOG_INFO("Diegetic camera online: eye=(%.1f,%.1f,%.1f) look=(%.1f,%.1f,%.1f) map=%d sel=%u id0=0x%08X pos_ok=%d (%.1f,%.1f,%.1f)",
                 eye[0], eye[1], eye[2], look[0], look[1], look[2], map_open ? 1 : 0,
                 sel_count, sel_count ? sel_handles[0] : 0u, uok ? 1 : 0, upos[0], upos[1], upos[2]);
    }

    // Poll diegetic ping & platoon-claim hotkeys ONLY when this game window is focused and menu is closed!
    if (hwnd && get_real_fg_hwnd() == hwnd && !overlay::is_menu_open()) {
        bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
        bool lmb = alt && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
        bool rmb = alt && ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
        bool mid = alt && (((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0) || ((GetAsyncKeyState('E') & 0x8000) != 0));
        bool key_t = alt && ((GetAsyncKeyState('T') & 0x8000) != 0);

        auto try_cursor_ping = [&](uint8_t kind) {
            if (!has_inv) return;
            POINT pt{};
            RECT rc{};
            if (!GetCursorPos(&pt) || !ScreenToClient(hwnd, &pt) || !GetClientRect(hwnd, &rc)) return;
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;
            if (w < 64 || h < 64) return;
            if (pt.x < 0 || pt.y < 0 || pt.x > w || pt.y > h) return;
            float ndc_x = (static_cast<float>(pt.x) / static_cast<float>(w)) * 2.0f - 1.0f;
            float ndc_y = 1.0f - (static_cast<float>(pt.y) / static_cast<float>(h)) * 2.0f;
            float hit[3] = {};
            if (raycast_ndc_to_terrain(intereff, vp, inv_vp, eye, ndc_x, ndc_y, hit)) {
                ls.emit_tactical_ping(kind, hit[0], hit[1], hit[2]);
            }
        };

        if (lmb && !g_alt_lmb_prev) try_cursor_ping(0); // MOVE / LOOK
        if (rmb && !g_alt_rmb_prev) try_cursor_ping(1); // ENEMY / ALERT
        if (mid && !g_alt_mid_prev) try_cursor_ping(2); // DEFEND / SUPPORT
        if (key_t && !g_alt_t_prev && sel_count > 0) {
            ls.toggle_platoon_claim(sel_handles[0], sel_handles[0]);
        }
        g_alt_lmb_prev = lmb;
        g_alt_rmb_prev = rmb;
        g_alt_mid_prev = mid;
        g_alt_t_prev   = key_t;
    } else {
        g_alt_lmb_prev = g_alt_rmb_prev = g_alt_mid_prev = g_alt_t_prev = false;
    }

    // Broadcast local presence (camera look-at + selected handles) at ~12 Hz out-of-band
    uint64_t now = GetTickCount64();
    if (now - g_last_presence_send_ms >= 80) {
        g_last_presence_send_ms = now;
        proto::PeerPresencePayload pp{};
        pp.sender_role = ls.is_host() ? 0 : 1;
        pp.map_open = map_open ? 1 : 0;
        pp.selected_count = static_cast<uint8_t>(sel_count);
        pp.cam_x = look[0]; pp.cam_y = look[1]; pp.cam_z = look[2];
        pp.eye_x = eye[0];  pp.eye_y = eye[1];  pp.eye_z = eye[2];
        for (uint32_t i = 0; i < sel_count; ++i) pp.selected_handles[i] = sel_handles[i];
        ls.send_local_presence(pp);
    }

    // Build complete resolved world-space scene for D3D11 overlay (safe POD snapshot)
    auto ds = ls.get_diegetic_snapshot();
    DiegeticScene scene;
    scene.valid = true;
    scene.local_map_open = map_open;
    memcpy(scene.view_proj, vp, sizeof(vp));
    memcpy(scene.local_eye, eye, sizeof(eye));
    memcpy(scene.local_look, look, sizeof(look));
    scene.has_peer_cam = ds.peer_presence.valid;
    scene.peer_map_open = ds.peer_presence.map_open;
    scene.peer_role = ds.peer_presence.sender_role;
    scene.peer_cam[0] = ds.peer_presence.cam_x;
    scene.peer_cam[1] = ds.peer_presence.cam_y;
    scene.peer_cam[2] = ds.peer_presence.cam_z;
    scene.pings = std::move(ds.pings);

    // Merge peer-selected units, recently peer-ordered units, and claimed platoon leaders
    std::map<uint32_t, DiegeticUnitMarker> by_handle;
    for (uint32_t h : ds.peer_presence.selected_handles) {
        auto& m = by_handle[h];
        m.handle = h;
        m.platoon = h;
        m.peer_selected = true;
    }
    for (const auto& fl : ds.order_flashes) {
        float age = static_cast<float>(now - fl.created_ms) / 1000.0f;
        for (uint32_t h : fl.handles) {
            auto& m = by_handle[h];
            m.handle = h;
            m.platoon = h;
            if (!m.peer_ordered || age < m.order_age_sec) {
                m.peer_ordered = true;
                m.order_sender_role = fl.sender_role;
                m.order_age_sec = age;
            }
        }
    }
    for (const auto& kv : ds.platoon_claims) {
        uint32_t rep = kv.second.rep_unit_handle;
        if (!rep) continue;
        auto& m = by_handle[rep];
        m.handle = rep;
        m.platoon = kv.first;
        m.claim_owner = kv.second.owner;
    }

    for (auto& kv : by_handle) {
        float pos[3] = {};
        if (seh_resolve_obj_pos(intereff, kv.first, pos)) {
            kv.second.x = pos[0];
            kv.second.y = pos[1];
            kv.second.z = pos[2];
            scene.unit_markers.push_back(kv.second);
        }
    }

    std::lock_guard<std::mutex> lk(g_diegetic_mtx);
    g_diegetic_scene = std::move(scene);
}

// IAT hook for base_shell!CreateProcessA (to sync tacgame_image.cfgpack on opgame -> tacgame)
using CreateProcessA_t = BOOL(WINAPI*)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
                                       BOOL, DWORD, LPVOID, LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);
CreateProcessA_t g_orig_CreateProcessA = nullptr;
std::string g_last_tac_cmdline;
std::mutex  g_pending_launch_mtx;
std::string g_pending_tac_app;
std::string g_pending_tac_cmd;
bool        g_has_pending_tac_launch = false;

// IAT hook for base_main!GetForegroundWindow & GetFocus (keeps sim & rendering alive when unfocused in Co-op!)
using GetForegroundWindow_t = HWND(WINAPI*)();
GetForegroundWindow_t g_orig_GetForegroundWindow = nullptr;
GetForegroundWindow_t g_orig_MainGetFocus        = nullptr;
std::atomic<HWND> g_game_hwnd{nullptr};
std::atomic<bool> g_is_coop_env{false};
constexpr char COOP_LAUNCH_ENV[] = "GTMF_COOP_LAUNCH"; // set by the menu process for the battle it starts

bool is_coop_keepalive_active() {
    return g_is_coop_env.load() || coop::LockstepManager::instance().get_hud_snapshot().bridge_connected;
}

HWND get_real_fg_hwnd() {
    return g_orig_GetForegroundWindow ? g_orig_GetForegroundWindow() : ::GetForegroundWindow();
}

bool is_game_focused() {
    HWND me = g_game_hwnd.load();
    if (!me) return true;
    return get_real_fg_hwnd() == me;
}

HWND WINAPI Detour_MainGetForegroundWindow() {
    HWND h = g_game_hwnd.load();
    if (h && is_coop_keepalive_active()) {
        return h;
    }
    return get_real_fg_hwnd();
}

HWND WINAPI Detour_MainGetFocus() {
    HWND h = g_game_hwnd.load();
    if (h && is_coop_keepalive_active()) {
        return h;
    }
    return g_orig_MainGetFocus ? g_orig_MainGetFocus() : ::GetFocus();
}

// =========================================================================
// Native Pre-Init Co-op Split-Window & Focus-Gated Input Isolation Hooks
// =========================================================================
// Instead of resizing HWND post-init inside Present (which mismatches D3D11
// depth buffer size & triggers Steam Overlay WndProc recursion), we report
// the virtual half-monitor geometry BEFORE i_window & i_render initialize!
std::atomic<bool> g_has_winpos{false};
RECT              g_winpos_rect{0, 0, 1280, 960};
int               g_winpos_x = 0, g_winpos_y = 0, g_winpos_w = 1280, g_winpos_h = 960;

void init_winpos_from_env(bool is_tacgame) {
    g_is_tacgame.store(is_tacgame);
    g_has_winpos.store(false);
    char slot_env[32] = {};
    g_is_coop_env.store(GetEnvironmentVariableA("GTMF_COOP_SLOT", slot_env, sizeof(slot_env)) > 0);
    if (!is_tacgame) return;
    char buf[64] = {};
    if (GetEnvironmentVariableA("GTMF_COOP_WINPOS", buf, sizeof(buf)) == 0 || !buf[0]) return;

    RECT work{0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    int work_w = work.right - work.left;
    int work_h = work.bottom - work.top;
    if (work_w < 1024) work_w = 1920;
    if (work_h < 600)  work_h = 1040;

    int x = 0, y = 0, w = 0, h = 0;
    if (_stricmp(buf, "left") == 0 || _stricmp(buf, "right") == 0) {
        bool is_right = (_stricmp(buf, "right") == 0);
        w = (work_w / 2) & ~1;
        // Standard 5:4 landscape cap (e.g. 1280x1024 on 2560x1440, 960x768 on 1920x1080)
        // so GTMF's 3D FOV & UI bars stay crisp and never distort into narrow portrait!
        int max_h = ((w * 4) / 5) & ~1;
        h = (work_h < max_h ? work_h : max_h) & ~1;
        x = is_right ? (work.left + w) : work.left;
        y = work.top + (work_h - h) / 2;
    } else if (_stricmp(buf, "left_full") == 0 || _stricmp(buf, "right_full") == 0) {
        bool is_right = (_stricmp(buf, "right_full") == 0);
        w = (work_w / 2) & ~1;
        h = work_h & ~1;
        x = is_right ? (work.left + w) : work.left;
        y = work.top;
    } else if (sscanf(buf, "%d,%d,%d,%d", &x, &y, &w, &h) == 4) {
        w &= ~1; h &= ~1;
    }

    if (w >= 640 && h >= 480) {
        g_winpos_x = x; g_winpos_y = y; g_winpos_w = w; g_winpos_h = h;
        g_winpos_rect = {x, y, x + w, y + h};
        g_has_winpos.store(true);
        LOG_INFO("Native Co-op split-window configured: (%d,%d) %dx%d from GTMF_COOP_WINPOS='%s' (work=%dx%d)",
                 x, y, w, h, buf, work_w, work_h);
    }
}

using RegisterClassExA_t     = ATOM(WINAPI*)(const WNDCLASSEXA*);
using DispatchMessageA_t     = LRESULT(WINAPI*)(const MSG*);
using GetMonitorInfoA_t      = BOOL(WINAPI*)(HMONITOR, LPMONITORINFO);
using GetSystemMetrics_t     = int(WINAPI*)(int);
using EnumDisplaySettingsA_t = BOOL(WINAPI*)(LPCSTR, DWORD, DEVMODEA*);
using CreateWindowExA_t      = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using SetWindowPos_t         = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
using MoveWindow_t           = BOOL(WINAPI*)(HWND, int, int, int, int, BOOL);
using ClipCursor_t           = BOOL(WINAPI*)(const RECT*);
using SetCursorPos_t         = BOOL(WINAPI*)(int, int);
using GetAsyncKeyState_t     = SHORT(WINAPI*)(int);
using GetKeyboardState_t     = BOOL(WINAPI*)(PBYTE);
using GetRawInputData_t      = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBuffer_t    = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);

RegisterClassExA_t     g_orig_MainRegisterClassExA  = nullptr;
DispatchMessageA_t     g_orig_MainDispatchMessageA  = nullptr;
WNDPROC                g_orig_game_class_wndproc    = nullptr;
GetMonitorInfoA_t      g_orig_MainGetMonitorInfoA   = nullptr;
GetSystemMetrics_t     g_orig_MainGetSystemMetrics  = nullptr;
CreateWindowExA_t      g_orig_MainCreateWindowExA   = nullptr;
SetWindowPos_t         g_orig_MainSetWindowPos      = nullptr;
MoveWindow_t           g_orig_MainMoveWindow        = nullptr;
GetAsyncKeyState_t     g_orig_MainGetAsyncKeyState  = nullptr;
GetKeyboardState_t     g_orig_MainGetKeyboardState  = nullptr;

GetMonitorInfoA_t      g_orig_RendGetMonitorInfoA   = nullptr;
GetSystemMetrics_t     g_orig_RendGetSystemMetrics  = nullptr;
EnumDisplaySettingsA_t g_orig_RendEnumDisplayA      = nullptr;
SetWindowPos_t         g_orig_RendSetWindowPos      = nullptr;

ClipCursor_t           g_orig_InputClipCursor       = nullptr;
SetCursorPos_t         g_orig_InputSetCursorPos     = nullptr;
GetAsyncKeyState_t     g_orig_InputGetAsyncKeyState = nullptr;
GetRawInputData_t      g_orig_InputGetRawInputData  = nullptr;
GetRawInputBuffer_t    g_orig_InputGetRawInputBuf   = nullptr;

BOOL WINAPI Detour_GetMonitorInfoA_Impl(HMONITOR hm, LPMONITORINFO lpmi, GetMonitorInfoA_t orig) {
    BOOL ok = orig ? orig(hm, lpmi) : ::GetMonitorInfoA(hm, lpmi);
    if (ok && lpmi && g_has_winpos.load()) {
        lpmi->rcMonitor = g_winpos_rect;
        lpmi->rcWork    = g_winpos_rect;
    }
    return ok;
}
BOOL WINAPI Detour_MainGetMonitorInfoA(HMONITOR hm, LPMONITORINFO lpmi) {
    return Detour_GetMonitorInfoA_Impl(hm, lpmi, g_orig_MainGetMonitorInfoA);
}
BOOL WINAPI Detour_RendGetMonitorInfoA(HMONITOR hm, LPMONITORINFO lpmi) {
    return Detour_GetMonitorInfoA_Impl(hm, lpmi, g_orig_RendGetMonitorInfoA);
}

int WINAPI Detour_GetSystemMetrics_Impl(int nIndex, GetSystemMetrics_t orig) {
    if (g_has_winpos.load()) {
        switch (nIndex) {
            case SM_CXSCREEN:
            case SM_CXVIRTUALSCREEN: return g_winpos_w;
            case SM_CYSCREEN:
            case SM_CYVIRTUALSCREEN: return g_winpos_h;
            case SM_XVIRTUALSCREEN:  return g_winpos_x;
            case SM_YVIRTUALSCREEN:  return g_winpos_y;
            default: break;
        }
    }
    return orig ? orig(nIndex) : ::GetSystemMetrics(nIndex);
}
int WINAPI Detour_MainGetSystemMetrics(int nIndex) {
    return Detour_GetSystemMetrics_Impl(nIndex, g_orig_MainGetSystemMetrics);
}
int WINAPI Detour_RendGetSystemMetrics(int nIndex) {
    return Detour_GetSystemMetrics_Impl(nIndex, g_orig_RendGetSystemMetrics);
}

BOOL WINAPI Detour_RendEnumDisplaySettingsA(LPCSTR dev, DWORD mode, DEVMODEA* dm) {
    BOOL ok = g_orig_RendEnumDisplayA ? g_orig_RendEnumDisplayA(dev, mode, dm) : ::EnumDisplaySettingsA(dev, mode, dm);
    if (ok && dm && g_has_winpos.load() && mode == ENUM_CURRENT_SETTINGS) {
        dm->dmPelsWidth  = static_cast<DWORD>(g_winpos_w);
        dm->dmPelsHeight = static_cast<DWORD>(g_winpos_h);
    }
    return ok;
}

bool should_swallow_alt_ping_msg(UINT msg) {
    if (!coop::LockstepManager::instance().is_lockstep_active()) return false;
    if ((::GetAsyncKeyState(VK_MENU) & 0x8000) == 0) return false;
    switch (msg) {
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
            return true;
        default: return false;
    }
}

// Steam-Overlay-safe class WndProc wrapper installed at RegisterClassExA time (zero GWLP_WNDPROC mutation!)
LRESULT CALLBACK Detour_GameClassWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Capture main game HWND during CreateWindowExA's synchronous WM_NCCREATE/WM_CREATE/WM_SIZE so
    // Detour_MainGetForegroundWindow() is ALREADY active before base_main!0x202DA checks focus!
    if (!g_game_hwnd.load() && hwnd && GetParent(hwnd) == nullptr &&
        (msg == WM_NCCREATE || msg == WM_CREATE || msg == WM_SIZE)) {
        g_game_hwnd.store(hwnd);
    }
    // Route mouse/keyboard events to the in-game Co-op Menu & clickable HUD buttons first!
    if (overlay::handle_wnd_msg(hwnd, msg, static_cast<uintptr_t>(wp), static_cast<intptr_t>(lp))) {
        return 0;
    }
    if (g_is_tacgame.load() && is_coop_keepalive_active()) {
        if (msg == WM_ACTIVATEAPP && wp == FALSE) return 0;
        if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) return 0;
        if (msg == WM_KILLFOCUS) return 0;
        if (msg == WM_INPUT && get_real_fg_hwnd() != hwnd) return 0;
        if (should_swallow_alt_ping_msg(msg)) return 0;
    }
    if ((overlay::is_menu_open() || overlay::is_dragging_panel()) && msg == WM_INPUT) {
        return 0;
    }
    if (g_orig_game_class_wndproc) {
        return g_orig_game_class_wndproc(hwnd, msg, wp, lp);
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

ATOM WINAPI Detour_MainRegisterClassExA(const WNDCLASSEXA* lpWndClass) {
    if (lpWndClass && lpWndClass->lpfnWndProc &&
        lpWndClass->lpfnWndProc != &Detour_GameClassWndProc &&
        lpWndClass->lpfnWndProc != DefWindowProcA &&
        lpWndClass->lpfnWndProc != DefWindowProcW) {
        WNDCLASSEXA copy = *lpWndClass;
        g_orig_game_class_wndproc = lpWndClass->lpfnWndProc;
        copy.lpfnWndProc = &Detour_GameClassWndProc;
        LOG_INFO("Wrapped game class '%s' WndProc=%p cleanly at RegisterClassExA (Steam-Overlay-safe!)",
                 lpWndClass->lpszClassName ? lpWndClass->lpszClassName : "(atom)",
                 reinterpret_cast<void*>(g_orig_game_class_wndproc));
        return g_orig_MainRegisterClassExA ? g_orig_MainRegisterClassExA(&copy) : ::RegisterClassExA(&copy);
    }
    return g_orig_MainRegisterClassExA ? g_orig_MainRegisterClassExA(lpWndClass) : ::RegisterClassExA(lpWndClass);
}

LRESULT WINAPI Detour_MainDispatchMessageA(const MSG* lpMsg) {
    if (lpMsg && overlay::is_menu_open()) {
        // Ensure WM_CHAR / WM_KEYDOWN / mouse clicks reach our menu cleanly, never raw input!
        if (lpMsg->message == WM_INPUT) return 0;
    }
    if (lpMsg && g_is_tacgame.load() && coop::LockstepManager::instance().get_hud_snapshot().bridge_connected) {
        if (lpMsg->message == WM_INPUT && lpMsg->hwnd && get_real_fg_hwnd() != lpMsg->hwnd) return 0;
        if (should_swallow_alt_ping_msg(lpMsg->message)) return 0;
    }
    return g_orig_MainDispatchMessageA ? g_orig_MainDispatchMessageA(lpMsg) : ::DispatchMessageA(lpMsg);
}

HWND WINAPI Detour_MainCreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style,
                                       int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID lp) {
    bool is_main_win = (parent == nullptr && ((w >= 320 && h >= 200) || w == CW_USEDEFAULT));
    if (is_main_win && g_has_winpos.load()) {
        x = g_winpos_x; y = g_winpos_y; w = g_winpos_w; h = g_winpos_h;
    }
    HWND res = g_orig_MainCreateWindowExA
        ? g_orig_MainCreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, lp)
        : ::CreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, lp);
    if (is_main_win && res) {
        g_game_hwnd.store(res);
        ensure_late_module_hooks();
        // If another window (e.g. second 1-PC instance) currently holds foreground focus at startup,
        // immediately mark i_window active so loading & rendering run at full speed without needing a click!
        if (g_is_tacgame.load() && is_coop_keepalive_active()) {
            PostMessageA(res, WM_ACTIVATEAPP, TRUE, 0);
        }
        LOG_INFO("Captured main game HWND=%p at CreateWindowExA (%d,%d) %dx%d style=0x%08lX", res, x, y, w, h, style);
    }
    return res;
}

BOOL WINAPI Detour_SetWindowPos_Impl(HWND hWnd, HWND ins, int x, int y, int cx, int cy, UINT flags, SetWindowPos_t orig) {
    if (g_has_winpos.load() && hWnd && hWnd == g_game_hwnd.load() && !(flags & SWP_NOSIZE)) {
        x = g_winpos_x; y = g_winpos_y; cx = g_winpos_w; cy = g_winpos_h;
        flags &= ~SWP_NOMOVE;
    }
    return orig ? orig(hWnd, ins, x, y, cx, cy, flags) : ::SetWindowPos(hWnd, ins, x, y, cx, cy, flags);
}
BOOL WINAPI Detour_MainSetWindowPos(HWND hWnd, HWND ins, int x, int y, int cx, int cy, UINT flags) {
    return Detour_SetWindowPos_Impl(hWnd, ins, x, y, cx, cy, flags, g_orig_MainSetWindowPos);
}
BOOL WINAPI Detour_RendSetWindowPos(HWND hWnd, HWND ins, int x, int y, int cx, int cy, UINT flags) {
    return Detour_SetWindowPos_Impl(hWnd, ins, x, y, cx, cy, flags, g_orig_RendSetWindowPos);
}

BOOL WINAPI Detour_MainMoveWindow(HWND hWnd, int x, int y, int w, int h, BOOL repaint) {
    if (g_has_winpos.load() && hWnd && hWnd == g_game_hwnd.load()) {
        x = g_winpos_x; y = g_winpos_y; w = g_winpos_w; h = g_winpos_h;
    }
    return g_orig_MainMoveWindow ? g_orig_MainMoveWindow(hWnd, x, y, w, h, repaint) : ::MoveWindow(hWnd, x, y, w, h, repaint);
}

bool is_alt_ping_mouse_key(int vKey) {
    if (vKey != VK_LBUTTON && vKey != VK_RBUTTON && vKey != VK_MBUTTON) return false;
    return coop::LockstepManager::instance().is_lockstep_active() && ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
}

SHORT WINAPI Detour_MainGetAsyncKeyState(int vKey) {
    if (!is_game_focused() || overlay::is_menu_open() || is_alt_ping_mouse_key(vKey)) return 0;
    return g_orig_MainGetAsyncKeyState ? g_orig_MainGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
}

BOOL WINAPI Detour_MainGetKeyboardState(PBYTE lpKeyState) {
    if (!is_game_focused() || overlay::is_menu_open()) {
        if (lpKeyState) memset(lpKeyState, 0, 256);
        return TRUE;
    }
    return g_orig_MainGetKeyboardState ? g_orig_MainGetKeyboardState(lpKeyState) : ::GetKeyboardState(lpKeyState);
}

GetAsyncKeyState_t      g_orig_BasicGameGetAsyncKeyState = nullptr;
GetKeyboardState_t      g_orig_BasicGameGetKeyboardState = nullptr;

SHORT WINAPI Detour_BasicGameGetAsyncKeyState(int vKey) {
    if (!is_game_focused() || overlay::is_menu_open() || is_alt_ping_mouse_key(vKey)) return 0;
    return g_orig_BasicGameGetAsyncKeyState ? g_orig_BasicGameGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
}

BOOL WINAPI Detour_BasicGameGetKeyboardState(PBYTE lpKeyState) {
    if (!is_game_focused() || overlay::is_menu_open()) {
        if (lpKeyState) memset(lpKeyState, 0, 256);
        return TRUE;
    }
    return g_orig_BasicGameGetKeyboardState ? g_orig_BasicGameGetKeyboardState(lpKeyState) : ::GetKeyboardState(lpKeyState);
}

BOOL WINAPI Detour_InputClipCursor(const RECT* lpRect) {
    // Never trap the cursor in 1-PC split-window mode, while Co-op menu is open, or when unfocused!
    if (g_has_winpos.load() || overlay::is_menu_open()) return TRUE;
    if (!is_game_focused())  return TRUE;
    return g_orig_InputClipCursor ? g_orig_InputClipCursor(lpRect) : ::ClipCursor(lpRect);
}

BOOL WINAPI Detour_InputSetCursorPos(int x, int y) {
    if (!is_game_focused() || overlay::is_menu_open()) return TRUE;
    return g_orig_InputSetCursorPos ? g_orig_InputSetCursorPos(x, y) : ::SetCursorPos(x, y);
}

SHORT WINAPI Detour_InputGetAsyncKeyState(int vKey) {
    if (!is_game_focused() || overlay::is_menu_open() || is_alt_ping_mouse_key(vKey)) return 0;
    return g_orig_InputGetAsyncKeyState ? g_orig_InputGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
}

UINT WINAPI Detour_InputGetRawInputData(HRAWINPUT hRaw, UINT uiCmd, LPVOID pData, PUINT pcbSize, UINT cbHdr) {
    if ((!is_game_focused() || overlay::is_menu_open()) && pData != nullptr) {
        return static_cast<UINT>(-1);
    }
    UINT ret = g_orig_InputGetRawInputData
        ? g_orig_InputGetRawInputData(hRaw, uiCmd, pData, pcbSize, cbHdr)
        : ::GetRawInputData(hRaw, uiCmd, pData, pcbSize, cbHdr);
    if (ret != static_cast<UINT>(-1) && pData != nullptr && uiCmd == RID_INPUT &&
        coop::LockstepManager::instance().is_lockstep_active() &&
        ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)) {
        auto* raw = reinterpret_cast<RAWINPUT*>(pData);
        if (raw->header.dwType == RIM_TYPEMOUSE) {
            raw->data.mouse.usButtonFlags &= ~(RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_LEFT_BUTTON_UP |
                                               RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_UP |
                                               RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_UP);
        }
    }
    return ret;
}

UINT WINAPI Detour_InputGetRawInputBuffer(PRAWINPUT pData, PUINT pcbSize, UINT cbHdr) {
    if (!is_game_focused() || overlay::is_menu_open()) return 0;
    return g_orig_InputGetRawInputBuf
        ? g_orig_InputGetRawInputBuf(pData, pcbSize, cbHdr)
        : ::GetRawInputBuffer(pData, pcbSize, cbHdr);
}

std::atomic<bool> g_basic_render_hooked{false};
std::atomic<bool> g_basic_input_hooked{false};
std::atomic<bool> g_basic_sound_hooked{false};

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
constexpr uintptr_t GAME_PATH_STOP_WAIT_RET = 0x163D73;
MsvcpQpc_t g_orig_AdvGameMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_AdvPhysicMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_BasicGameMsvcpQpc = nullptr;
MsvcpQpc_t g_orig_AdvInterfMsvcpQpc = nullptr;

int64_t __cdecl Detour_DeterministicMsvcpQpc(MsvcpQpc_t orig_fn) {
    if (GetCurrentThreadId() == g_path_thread_id.load()) {
        if (g_path_lockstep_barrier.load()) {
            return g_path_fake_qpc.load();
        }
        // CRITICAL: When PathThread is NOT parked under our lockstep barrier (e.g. after peer disconnect),
        // it MUST see real wall-clock QPC or std::this_thread::sleep_for(10ms) spins forever on frozen sim time!
        return orig_fn ? orig_fn() : 0;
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
    // Ending a battle: the main thread waits here (sleep_for loop, adv_game+0x163C90) until the path thread has stopped.
    // Turns no longer advance by then, so on simulation time this wait would never end and the game froze.
    if (g_adv_game && reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_adv_game + GAME_PATH_STOP_WAIT_RET && g_orig_AdvGameMsvcpQpc) {
        if (g_orig_AdvGameSleep) g_orig_AdvGameSleep(1);
        return g_orig_AdvGameMsvcpQpc();
    }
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
    // Tick attached plugins INSIDE the official DT1 sim tick window (before SimTickMark(false))
    // so any engine PRNGs touched by plugins stay 100% inside the tick hash!
    if (!is_begin && g_intereff && tl_coop_plugin_ms > 0) {
        uint32_t dt_ms = tl_coop_plugin_ms;
        tl_coop_plugin_ms = 0;
        plugin_host::notify_sim_tick(g_intereff, dt_ms, true);
    }
    uint32_t ret = g_orig_sim_tick_mark(objman, is_begin, sim_time);
    if (!is_begin) {
        tl_last_dt1_hash = ret;
        tl_got_dt1_hash = true;
        // Track exact simulation time delta in offline Single-Player for pause/speed-accurate plugin ticks
        if (!g_outer_lockstep_armed.load() && sim_time > 0.0) {
            if (sim_time > 0.05) {
                g_battle_phase_started.store(true);
            }
            if (g_sp_last_sim_time >= 0.0 && sim_time > g_sp_last_sim_time) {
                double d_ms = (sim_time - g_sp_last_sim_time) * 1000.0;
                if (d_ms > 0.0 && d_ms < 2000.0) {
                    g_sp_pending_phys_ms += static_cast<uint32_t>(d_ms + 0.5);
                }
            }
            g_sp_last_sim_time = sim_time;
        }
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

// adv_interf's second order route (0x13FA0) first raises "ordered by the player" (+0x782) on every soldier it orders. Soldiers
// decide by it, but the recorded order does not carry it, so only the PC giving the order had it: that soldier then drew
// extra random numbers and the battle split. Hold it back here, mark the order, and raise it on both PCs when it runs.
constexpr uint32_t BG_ORDER_MARK = 0x314F4742; // "BGO1", appended to the event
constexpr size_t   UNIT_VT_SET_ORDERED = 0x5A0;
using SetOrdered_t = void(__fastcall*)(void*, uint8_t);
SetOrdered_t       g_orig_set_ordered = nullptr;
thread_local bool  tl_bg_replay = false;

void __fastcall Detour_SetOrdered(void* soldier, uint8_t on) {
    if (tl_bg_capture_mode) return;
    g_orig_set_ordered(soldier, on);
}

void seh_mark_ordered(void* units) {
    __try {
        void** list = *reinterpret_cast<void***>(units);
        const uint32_t n = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(units) + 0x0C);
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            if (!list[i]) continue;
            void** vt = *reinterpret_cast<void***>(list[i]);
            reinterpret_cast<SetOrdered_t>(vt[UNIT_VT_SET_ORDERED / 8])(list[i], 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { LOG_WARN("Could not mark the units of a shared order"); }
}

void replay_order(ReplayEvent_t replay_fn, const uint8_t* data, uint32_t size) {
    uint32_t mark = 0;
    if (size > 8) memcpy(&mark, data + size - 4, 4);
    tl_bg_replay = mark == BG_ORDER_MARK;
    replay_fn(g_intereff, data, tl_bg_replay ? size - 4 : size);
    tl_bg_replay = false;
}

void __fastcall Detour_CtrltimerRecordEvent(void* ct, const void* data, uint32_t size) {
    if (tl_bg_capture_mode) {
        std::vector<uint8_t> ev(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        ev.insert(ev.end(), reinterpret_cast<const uint8_t*>(&BG_ORDER_MARK), reinterpret_cast<const uint8_t*>(&BG_ORDER_MARK) + 4);
        coop::LockstepManager::instance().on_local_order_captured(ev.data(), static_cast<uint32_t>(ev.size()));
        return;
    }
    if (tl_capturing_order) {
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

// Opening the in-game menu (adv_interf+0x289C0) pauses the battle; this is the address that call returns to.
constexpr uintptr_t INTERF_MENU_PAUSE_RET = 0x28A21;

void __fastcall Detour_CtrltimerSetPaused(void* ct, uint8_t paused) {
    if (coop::LockstepManager::instance().is_lockstep_active() && !tl_in_lockstep_tick) {
        // In co-op the menu only opens: one player's menu must not stop the battle for both. The pause key still works.
        if (g_adv_interf && reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_adv_interf + INTERF_MENU_PAUSE_RET) return;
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
    if (tl_bg_replay && units) seh_mark_ordered(units);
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
    auto orig = reinterpret_cast<ThreadPoolInit_t>(g_hk_threadpool_init.trampoline);
    // Launched as a co-op battle (by the menu with a bridge running, or by the bridge): every sync fix is installed below,
    // so wait for the bridge pipe instead of mistaking the battle for single-player.
    const bool coop_launch = g_is_coop_env.load() || GetEnvironmentVariableA(COOP_LAUNCH_ENV, nullptr, 0) > 0;
    if (g_is_tacgame.load() && coop_launch &&
        !coop::LockstepManager::instance().get_hud_snapshot().bridge_connected) {
        const uint64_t t0 = GetTickCount64();
        while (!coop::LockstepManager::instance().get_hud_snapshot().bridge_connected && GetTickCount64() - t0 < 6000) {
            Sleep(10);
        }
        if (coop::LockstepManager::instance().get_hud_snapshot().bridge_connected) {
            LOG_INFO("Waited %llu ms for the co-op bridge before loading the battle", GetTickCount64() - t0);
        } else {
            LOG_ERROR("Co-op launch, but no bridge within 6 s: loading as single-player, a co-op battle would NOT stay in sync");
        }
    }
    if (g_is_tacgame.load() && coop::LockstepManager::instance().get_hud_snapshot().bridge_connected) {
        if (HMODULE h_physic = GetModuleHandleA("adv_physic.codelib")) {
            apply_physic_ptrhash_patches(reinterpret_cast<uintptr_t>(h_physic));
            for (const uintptr_t t : rva::PHYSIC_SET_ORDERED_VTABLES) {
                auto* unit_vt = reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(h_physic) + t);
                if (unit_vt[UNIT_VT_SET_ORDERED / 8] == reinterpret_cast<uintptr_t>(h_physic) + rva::PHYSIC_SET_ORDERED)
                    hook::swap_vtable_slot(unit_vt, UNIT_VT_SET_ORDERED, reinterpret_cast<void*>(&Detour_SetOrdered),
                                           reinterpret_cast<void**>(&g_orig_set_ordered), true);
                else LOG_WARN("Unit order flag not found at adv_physic+0x%zX: some orders may desync", t);
            }
            tree_order::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("basic_physic.codelib")));
            smoke_sync::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("adv_render.codelib")));
            shared_camera::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("basic_render.codelib")), reinterpret_cast<uintptr_t>(GetModuleHandleA("adv_render.codelib")),
                                   reinterpret_cast<uintptr_t>(h_physic));
            aircraft_order::install(reinterpret_cast<uintptr_t>(h_physic));
            track_belt::install(reinterpret_cast<uintptr_t>(h_physic));
        }
        approx_math::apply(); clean_memory::install(); ignore_saved_layout();
        LOG_INFO("ThreadPoolInit intercepted: requested=%u -> forcing 1 thread for Co-op determinism", num_threads);
        orig(pool, 1);
    } else {
        LOG_INFO("ThreadPoolInit (%s): keeping native %u threads untouched",
                 g_is_tacgame.load() ? "offline SP" : "OPGAME menu", num_threads);
        orig(pool, num_threads);
    }
}

void arm_outer_lockstep_if_ready();

void __fastcall Detour_SetBattleSeed(void* objman, uint32_t seed) {
    ensure_objman_hooked(objman);
    auto& ls = coop::LockstepManager::instance();
    auto snap = ls.get_hud_snapshot();
    // Wait briefly for first PeerStatus from bridge so Client NEVER races ahead thinking it is Host!
    if (snap.bridge_connected && !ls.is_role_known()) {
        LOG_INFO("Waiting up to 2s for bridge role (PeerStatus) before SetBattleSeed...");
        for (int w = 0; w < 200 && !ls.is_role_known(); ++w) {
            Sleep(10);
        }
        snap = ls.get_hud_snapshot();
    }
    // Only clamp live thread pool active count at objman+0x1798 when running Co-op (keep full threads in SP!)
    if (snap.bridge_connected) {
        uint32_t* pool_cnt = reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(objman) + 0x1798);
        if (*pool_cnt > 1) {
            LOG_INFO("Clamping i_objman ThreadPool active count %u -> 1 for Co-op determinism", *pool_cnt);
            *pool_cnt = 1;
        }
    }
    uint32_t synced = 0;
    if (!ls.is_host() && snap.bridge_connected) {
        // Wait briefly for Host's BattleSeedSync so Client NEVER races ahead with a mismatched random seed!
        if (!ls.has_synced_seed(synced)) {
            LOG_INFO("Client waiting up to 4s for Host BattleSeedSync before SetBattleSeed...");
            for (int w = 0; w < 400 && !ls.has_synced_seed(synced); ++w) {
                Sleep(10);
            }
        }
        if (ls.has_synced_seed(synced)) {
            LOG_INFO("Client overriding DT1 battle_seed 0x%08X -> Host seed 0x%08X", seed, synced);
            seed = synced;
        } else {
            LOG_WARN("Client timed out waiting for Host BattleSeedSync; keeping local seed 0x%08X", seed);
        }
        // Also patch any pre-cached in-memory AZCF user_opts.cfgpack buffer in i_filesys with Host's sim opts!
        proto::SimOptsPayload host_opts{};
        if (!ls.has_synced_sim_opts(host_opts)) {
            for (int w = 0; w < 50 && !ls.has_synced_sim_opts(host_opts); ++w) {
                Sleep(10);
            }
        }
        if (ls.has_synced_sim_opts(host_opts)) {
            // Sync blood & pop_turret immediately via i_env vtable overrides (i_env reads them before SetBattleSeed!)
            for (size_t k = 0; k < proto::SIM_OPT_COUNT; ++k) {
                if (!(host_opts.valid_mask & (1u << k))) continue;
                if (strcmp(proto::kSimOptNames[k], "pop_turret") == 0) {
                    g_override_pop_turret.store(host_opts.values[k] ? 1 : 0);
                } else if (strcmp(proto::kSimOptNames[k], "blood") == 0) {
                    g_override_blood.store(host_opts.values[k] ? 1 : 0);
                } else if (strcmp(proto::kSimOptNames[k], "ext_horizont") == 0) {
                    g_override_horizon.store(static_cast<int>(host_opts.values[k] > 3 ? 3 : host_opts.values[k]));
                }
            }
            std::string rel_opts = resolve_active_user_opts_relpath();
            int found_keys = 0;
            uint32_t changed_mask = 0;
            uint32_t old_vals[proto::SIM_OPT_COUNT] = {};
            int patched_keys = seh_patch_inmemory_user_opts(
                objman, rel_opts.c_str(), &host_opts, &found_keys, &changed_mask, old_vals);
            std::string diff_str;
            for (size_t k = 0; k < proto::SIM_OPT_COUNT; ++k) {
                if (changed_mask & (1u << k)) {
                    if (!diff_str.empty()) diff_str += ", ";
                    diff_str += std::string(proto::kSimOptNames[k]) + ":" +
                                std::to_string(old_vals[k]) + "->" + std::to_string(host_opts.values[k]);
                }
            }
            LOG_INFO("Client in-memory user_opts sync ('%s'): found=%d patched=%d (mask=0x%03X)%s%s",
                     rel_opts.c_str(), found_keys, patched_keys, host_opts.valid_mask,
                     diff_str.empty() ? "" : " changes=", diff_str.c_str());
        } else {
            LOG_WARN("Client did not receive Host SimOptsSync before SetBattleSeed; sim options may differ!");
        }
    } else {
        LOG_INFO("DT1 SetBattleSeed observed: 0x%08X (objman=%p)", seed, objman);
    }
    coop::LockstepManager::instance().on_battle_seed_observed(seed);
    g_battle_seed_cached.store(seed);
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
    uint32_t path_passes = 0;
    std::vector<GenSnapEntry> entries;
};
TurnGenSnap g_gen_ring[8];

using HumanVoiceTick_t = void(__fastcall*)(void* hum);

void __fastcall Detour_HumanVoiceTick(void* hum) {
    auto orig = reinterpret_cast<HumanVoiceTick_t>(g_hk_human_voice_tick.trampoline);
    if (!hum || !coop::LockstepManager::instance().is_lockstep_active()) {
        orig(hum);
        return;
    }
    auto* lcg_ptr = reinterpret_cast<uint32_t*>(
        reinterpret_cast<uintptr_t>(hum) + rva::PHYSIC_HUMAN_OFF_LCG);
    const uint32_t saved_sim_lcg = *lcg_ptr;
    const uintptr_t key = reinterpret_cast<uintptr_t>(hum);

    uint32_t voice_lcg = 0;
    AcquireSRWLockExclusive(&g_voice_lcg_lock);
    if (g_voice_lcg_map.size() > 8192) g_voice_lcg_map.clear();
    auto it = g_voice_lcg_map.find(key);
    if (it != g_voice_lcg_map.end()) {
        voice_lcg = it->second;
    } else {
        voice_lcg = saved_sim_lcg ^ 0x9E3779B9u;
        g_voice_lcg_map.emplace(key, voice_lcg);
    }
    ReleaseSRWLockExclusive(&g_voice_lcg_lock);

    *lcg_ptr = voice_lcg;
    orig(hum);
    const uint32_t next_voice_lcg = *lcg_ptr;
    *lcg_ptr = saved_sim_lcg;

    AcquireSRWLockExclusive(&g_voice_lcg_lock);
    g_voice_lcg_map[key] = next_voice_lcg;
    ReleaseSRWLockExclusive(&g_voice_lcg_lock);
}

static thread_local uint32_t tl_wheel_fx_sim_lcg = 0;

using VehicleWheelFx_t = void(__fastcall*)(void* vehicle, float sim_dt);

// Wheel dust/dirt emitters only run (and only draw random numbers) when the wheel is near and in view of the
// LOCAL camera (adv_render+0x348A0), yet they draw from the vehicle's gameplay LCG. Moving one player's camera
// would shift that vehicle's later gameplay rolls, so give the effects a separate cosmetic stream.
void __fastcall Detour_VehicleWheelFx(void* vehicle, float sim_dt) {
    auto orig = reinterpret_cast<VehicleWheelFx_t>(g_hk_vehicle_wheel_fx.trampoline);
    if (!vehicle || !coop::LockstepManager::instance().is_lockstep_active()) {
        orig(vehicle, sim_dt);
        return;
    }
    static thread_local uint32_t tl_cosmetic_lcg = 0x6D2B79F5u;
    auto* lcg_ptr = reinterpret_cast<uint32_t*>(
        reinterpret_cast<uintptr_t>(vehicle) + rva::PHYSIC_VEHICLE_OFF_LCG);
    const uint32_t saved_sim_lcg = *lcg_ptr;
    tl_wheel_fx_sim_lcg = saved_sim_lcg;
    *lcg_ptr = tl_cosmetic_lcg;
    orig(vehicle, sim_dt);
    tl_cosmetic_lcg = *lcg_ptr;
    *lcg_ptr = saved_sim_lcg;
}

using WheelDust_t = void(__fastcall*)(void* wheel, float sim_dt, uint8_t wet);

// Not all wheel dust is cosmetic: this part also sets how big the vehicle's next dust puff is (vehicle+0xD08), and
// those puffs block line of sight. It runs on and off camera, but after camera-dependent draws from the same stream,
// so start each wheel from numbers both PCs share.
void __fastcall Detour_WheelDust(void* wheel, float sim_dt, uint8_t wet) {
    auto orig = reinterpret_cast<WheelDust_t>(g_hk_wheel_dust.trampoline);
    if (wheel && coop::LockstepManager::instance().is_lockstep_active()) {
        auto* w = static_cast<uint8_t*>(wheel);
        if (auto* vehicle = *reinterpret_cast<uint8_t**>(w + rva::WHEEL_OFF_VEHICLE)) {
            uint32_t h = tl_wheel_fx_sim_lcg ^ 2166136261u;
            for (size_t i = 0; i < 12; ++i) h = (h ^ w[rva::WHEEL_OFF_POS + i]) * 16777619u;
            *reinterpret_cast<uint32_t*>(vehicle + rva::PHYSIC_VEHICLE_OFF_LCG) = h;
        }
    }
    orig(wheel, sim_dt, wet);
}

using HumanSwayTick_t = void(__fastcall*)(void* hum, float sim_dt);

// Aiming sway moves the soldier's head, where sight lines start, so both PCs must get the same sway. shared_camera
// makes it run for everyone; here it gets its own numbers, the same on both PCs, instead of the soldier's gameplay LCG.
void __fastcall Detour_HumanSwayTick(void* hum, float sim_dt) {
    auto orig = reinterpret_cast<HumanSwayTick_t>(g_hk_human_sway_tick.trampoline);
    if (!hum || !coop::LockstepManager::instance().is_lockstep_active()) {
        orig(hum, sim_dt);
        return;
    }
    auto* lcg_ptr = reinterpret_cast<uint32_t*>(
        reinterpret_cast<uintptr_t>(hum) + rva::PHYSIC_HUMAN_OFF_LCG);
    const uint32_t saved_sim_lcg = *lcg_ptr;
    const uint32_t turn = coop::LockstepManager::instance().get_hud_snapshot().current_turn;
    *lcg_ptr = (saved_sim_lcg ^ turn * 0x9E3779B1u) * 16777619u;
    orig(hum, sim_dt);
    *lcg_ptr = saved_sim_lcg;
}

using SquadVoiceTick_t = void(__fastcall*)(void* divs, void* squad, float sim_dt);

void __fastcall Detour_SquadVoiceTick(void* divs, void* squad, float sim_dt) {
    auto orig = reinterpret_cast<SquadVoiceTick_t>(g_hk_squad_voice_tick.trampoline);
    if (!divs || !coop::LockstepManager::instance().is_lockstep_active()) {
        orig(divs, squad, sim_dt);
        return;
    }
    auto* lcg_ptr = reinterpret_cast<uint32_t*>(
        reinterpret_cast<uintptr_t>(divs) + rva::GAME_DIVISIONS_OFF_LCG);
    const uint32_t saved_sim_lcg = *lcg_ptr;
    if (!g_squad_voice_lcg_init) {
        g_squad_voice_lcg = saved_sim_lcg ^ 0xA5A55A5Au;
        g_squad_voice_lcg_init = true;
    }
    *lcg_ptr = g_squad_voice_lcg;
    orig(divs, squad, sim_dt);
    g_squad_voice_lcg = *lcg_ptr;
    *lcg_ptr = saved_sim_lcg;
}

void capture_dt1_ring(void* objman, uint32_t turn_id) {
    if (!objman) return;
    auto* head = *reinterpret_cast<RndTreeNode**>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
    if (!head) return;
    auto& slot = g_gen_ring[turn_id & 7u];
    slot.turn_id = turn_id;
    slot.path_passes = g_path_pass_count.load();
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
    LOG_INFO("=== DT1 EXACT RING DUMP turn=%u pp=%u (%zu gens) ===", turn_id, slot.path_passes, slot.entries.size());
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
    // Measure real wall-clock render frame dt via raw QPC so camera/2D-map/input stay buttery-smooth 60-144 FPS
    // even while the lockstep simulation steps at 20 Hz, pauses, or waits on WAN packets!
    {
        static LARGE_INTEGER s_qpc_freq = []() { LARGE_INTEGER f{}; ::QueryPerformanceFrequency(&f); return f; }();
        static LARGE_INTEGER s_last_qpc{};
        LARGE_INTEGER now_qpc{};
        ::QueryPerformanceCounter(&now_qpc);
        if (s_last_qpc.QuadPart != 0 && s_qpc_freq.QuadPart > 0) {
            double dt_sec = static_cast<double>(now_qpc.QuadPart - s_last_qpc.QuadPart) /
                            static_cast<double>(s_qpc_freq.QuadPart);
            if (dt_sec < 0.0005) dt_sec = 0.0005;
            if (dt_sec > 0.05)   dt_sec = 0.05;
            g_real_render_dt.store(static_cast<float>(dt_sec));
        }
        s_last_qpc = now_qpc;
    }

    if (!g_outer_lockstep_armed.load()) {
        smooth_units::on_frame(false, false);
        auto orig = reinterpret_cast<ReadTrackFrame_t>(g_hk_read_track_frame.trampoline);
        return orig(ts, timer);
    }

    auto& ls = coop::LockstepManager::instance();
    // Always clear stack/static pointer before populating (never let base_main free our static!)
    uintptr_t empty_vec[3] = {0, 0, 0};

    if (ls.is_lockstep_active() && ls.pop_next_turn(g_pending_turn)) {
        tl_has_pending_turn = true;
        tl_frame_had_turn   = true;
        smooth_units::on_frame(true, true);
        begin_track_frame(true);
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
    smooth_units::on_frame(ls.is_lockstep_active(), false);
    begin_track_frame(false);
    *reinterpret_cast<float*>(ts + 0x0C)    = 0.0f;
    *reinterpret_cast<uint32_t*>(ts + 0x10) = 0;
    *reinterpret_cast<uint32_t*>(ts + 0x60) = 0;
    *reinterpret_cast<uint8_t*>(ts + 0x64)  = 1;
    memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
    return 1;
}

void arm_outer_lockstep_if_ready() {
    if (!g_base_main || !g_adv_interf || g_outer_lockstep_armed.load() || g_sp_fallback_permanent.load()) return;
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (snap.bridge_connected && !snap.peer_dropped_mid_battle) {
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
            if (wr == WAIT_OBJECT_0) {
                LOG_INFO("Engaged Path thread lockstep barrier (park_wait=OK, pm+3C8=%u)", p3c8);
            } else {
                // CRITICAL: Never leave g_path_lockstep_barrier=true after TIMEOUT or Detour_CtrltimerTick
                // will hang 2s+ per turn waiting on g_path_done_ev!
                g_path_lockstep_barrier.store(false);
                if (g_path_go_ev) SetEvent(g_path_go_ev);
                LOG_ERROR("Path thread lockstep barrier TIMEOUT (pm+3C8=%u) -> aborted barrier cleanly to prevent freeze!", p3c8);
            }
        }
    }
}

void release_path_lockstep_barrier() {
    if (g_path_lockstep_barrier.exchange(false)) {
        if (g_path_go_ev) SetEvent(g_path_go_ev);
        LOG_INFO("Released Path thread lockstep barrier");
    }
}

void disarm_outer_lockstep_for_sp() {
    if (coop::LockstepManager::instance().has_lockstep_ever_activated()) {
        g_sp_fallback_permanent.store(true);
    }
    release_path_lockstep_barrier();
    if (g_base_main && g_outer_lockstep_armed.exchange(false)) {
        auto get_ts = reinterpret_cast<GetTrackState_t>(g_base_main + rva::MAIN_GET_TRACK_STATE);
        uint8_t* ts = get_ts();
        uintptr_t empty_vec[3] = {0, 0, 0};
        memcpy(ts + 0x18, empty_vec, sizeof(empty_vec));
        *reinterpret_cast<uint32_t*>(ts + 0x00) = 0;
        *reinterpret_cast<uint8_t*>(ts + 0x04)  = 0;
        LOG_INFO("Disarmed outer DT3 lockstep frame pump -> returned cleanly to Single-Player");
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
        // Offline / Single-Player mode: completely untouched (+ passive DT1 diagnostics & SP plugin ticks)
        tl_got_dt1_hash = false;
        orig(ct, real_dt, arg3);
        if (g_intereff) {
            if (g_sp_pending_phys_ms > 0) {
                uint32_t dt_ms = g_sp_pending_phys_ms;
                g_sp_pending_phys_ms = 0;
                plugin_host::notify_sim_tick(g_intereff, dt_ms, false);
            } else {
                plugin_host::notify_sim_tick(g_intereff, 0, false);
            }
        }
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
    uint16_t fp_stage[4] = {diag_capture::fp_mode(), 0, 0, 0};
    diag_capture::mark_stage(objman, 0);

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
            if (plugin_host::dispatch_committed_event(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()))) {
                continue;
            }
            if (place_sync::dispatch(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()), g_battle_phase_started.load())) {
                continue;
            }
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
                    uint32_t sub = 0;
                    if (ev.size() >= 8) memcpy(&sub, ev.data() + 4, 4);
                    ScopedTacPlcLock plc_lock;
                    LOG_INFO("Replaying DT3d phase/placement event (sub=%u, %zu bytes) on turn %u",
                             sub, ev.size(), g_pending_turn.turn_id);
                    replay_fn(g_intereff, ev.data(), static_cast<uint32_t>(ev.size()));
                    if (sub == 1) {
                        // Deployment finalized & tac_plc + DT1 RNGs restored identically on both peers!
                        g_det_rand_state.store(g_battle_seed_cached.load() ^ 0x517CC1B7u);
                    } else if (sub == 2) {
                        g_det_rand_state.store(g_battle_seed_cached.load() ^ 0x517CC1B7u);
                        g_battle_phase_started.store(true);
                        LOG_INFO("Battle Phase active (turn=%u) -> full per-turn DT1 desync checking armed!",
                                 g_pending_turn.turn_id);
                    }
                } else {
                    replay_order(replay_fn, ev.data(), static_cast<uint32_t>(ev.size()));
                }
            }
        }
    }

    fp_stage[1] = diag_capture::fp_mode();
    diag_capture::mark_stage(objman, 1);

    // 3. Step the exact TickSlice already placed in TrackState by Detour_ReadTrackFrame!
    tl_got_dt1_hash = false;
    tl_coop_plugin_ms = (!g_pending_turn.paused && g_active_slice.phys_ms > 0) ? g_active_slice.phys_ms : 0u;
    orig(ct, g_active_slice.visual_dt, arg3);
    fp_stage[2] = diag_capture::fp_mode();
    diag_capture::mark_stage(objman, 2);

    // Fallback if SimTickMark(false) did not run on this slice (e.g. deployment phase)
    if (tl_coop_plugin_ms > 0 && g_intereff) {
        uint32_t dt_ms = tl_coop_plugin_ms;
        tl_coop_plugin_ms = 0;
        plugin_host::notify_sim_tick(g_intereff, dt_ms, true);
    }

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
            if (WaitForSingleObject(g_path_done_ev, 2000) != WAIT_OBJECT_0) {
                LOG_ERROR("Path thread drain TIMEOUT on pass %d -> releasing barrier cleanly to prevent freeze!", pass);
                release_path_lockstep_barrier();
                break;
            }
            if (!pm) break;
            auto* cs = reinterpret_cast<CRITICAL_SECTION*>(pm + 0x0F0);
            EnterCriticalSection(cs);
            bool more = (*reinterpret_cast<volatile uint32_t*>(pm + 0x3C8) == 0) &&
                        path_manager_has_work_locked(pm);
            LeaveCriticalSection(cs);
            if (!more) break;
        }
    }

    fp_stage[3] = diag_capture::fp_mode();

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
    // During Deployment Phase, Host arranges troops freely (e.g. auto-deploy, dragging squads);
    // End Placement (DT3d sub=1) syncs the complete tac_plc + restores all 93 DT1 RNG states on both peers.
    uint32_t report_hash = g_battle_phase_started.load() ? dt1_hash : 0u;
    ls.on_turn_executed(g_pending_turn.turn_id, report_hash, sim_ms);
    diag_capture::on_turn(objman, g_intereff, g_pending_turn.turn_id, sim_ms, g_battle_phase_started.load(),
                          g_pending_turn.events, fp_stage);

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

// The engine never gives orders during deployment, so it draws their paths without checking that the drawing exists yet
// and crashes both PCs when a synced order arrives early. Only the drawing is skipped; the order itself still runs.
void __fastcall Detour_OrderPaths(void* intereff) {
    const auto* p = static_cast<const uint8_t*>(intereff);
    int id;
    memcpy(&id, p + rva::INTERF_OFF_PATHS_ID + 4 * (p[rva::INTERF_OFF_PATHS_FLIP] & 1), 4);
    if (id == -1) return;
    reinterpret_cast<void(__fastcall*)(void*)>(g_hk_order_paths.trampoline)(intereff);
}

int __fastcall Detour_IssueOrder(void* intereff, uint8_t play_snd, void* ord, void* units, void* mods, uint8_t f1, uint8_t f2) {
    g_intereff = intereff;
    ensure_tactics_vt_hooked(intereff);
    void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
    ensure_ctrltimer_vt_hooked(ct);

    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        // Emit brief out-of-band order flash for partner HUD over exact ordered units!
        uint32_t sh[proto::MAX_SYNC_HANDLES] = {};
        uint32_t sc = seh_read_unit_ptr_array_ids(units, sh, proto::MAX_SYNC_HANDLES);
        if (sc == 0) sc = seh_read_selected_obj_ids(intereff, sh, proto::MAX_SYNC_HANDLES);
        if (sc > 0) {
            LOG_INFO("Emitting peer order flash for %u units (id0=0x%08X)", sc, sh[0]);
            coop::LockstepManager::instance().emit_local_order_flash(std::vector<uint32_t>(sh, sh + sc));
        }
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
        uint32_t sh[proto::MAX_SYNC_HANDLES] = {};
        uint32_t sc = seh_read_selected_obj_ids(intereff, sh, proto::MAX_SYNC_HANDLES);
        if (sc > 0) {
            coop::LockstepManager::instance().emit_local_order_flash(std::vector<uint32_t>(sh, sh + sc));
        }
        tl_bg_capture_mode = true;
        orig(intereff);
        tl_bg_capture_mode = false;
        return;
    }
    orig(intereff);
}

void __fastcall Detour_HiderTick(void* hider, float dt) {
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    auto orig = reinterpret_cast<FloatTick_t>(g_hk_hider_tick.trampoline);
    orig(hider, dt);
}

// Full-screen fade (binocular exit / magnification switch paints opaque black, then counts down).
// Its countdown runs on the outer frame_dt, which co-op zeroes while paused or waiting for the peer,
// so the screen stayed black until the simulation moved again. Drive it with real render time.
void __fastcall Detour_FaderTick(void* fader, const void* tick_ev) {
    auto orig = reinterpret_cast<void(__fastcall*)(void*, const void*)>(g_hk_fader_tick.trampoline);
    if (!g_outer_lockstep_armed.load()) {
        orig(fader, tick_ev);
        return;
    }
    float ev[8] = {};
    ev[0x10 / sizeof(float)] = g_real_render_dt.load(); // the handler reads nothing else from the event
    orig(fader, ev);
}

void __fastcall Detour_CursorTickThunk(void* cursor, const uint8_t* tick_ev) {
    float dt = 0.0f;
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    } else if (tick_ev) {
        dt = *reinterpret_cast<const float*>(tick_ev + 0x10);
    }
    auto impl = reinterpret_cast<FloatTick_t>(g_basic_game + rva::BASIC_GAME_CURSOR_TICK_IMPL);
    impl(cursor, dt);
}

void __fastcall Detour_InterfUiTimerTick(void* intereff, float dt, uint8_t force) {
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    auto orig = reinterpret_cast<InterfUiTimer_t>(g_hk_interf_ui_timer.trampoline);
    orig(intereff, dt, force);
}

// One NaN in i_gamecam feeds back into itself, so the view stays black for good. Remember the last valid view and return to it.
// These are i_gamecam offsets: never write them to i_camera (intereff+0x1F8), which itself turns the view into NaN (fixed in v0.4.3).
struct CamSpan { uint16_t off, size; };
constexpr CamSpan k_cam_spans[] = {{0x190, 0xC0}, {0x2A0, 0x70}, {0x32C, 0x30}, {0x3D8, 8}, {0x400, 4}, {0x410, 4}, {0x41C, 4}, {0x43C, 0x14}};
constexpr CamSpan k_view_span = {0xF0, 0x164}; // i_camera ([i_gamecam+0x380]): its matrices, which i_gamecam reads back every frame
constexpr uint16_t k_cam_checks[] = {0x1F0, 0x1F4, 0x200, 0x204, 0x208, 0x230, 0x238, 0x240, 0x244, 0x248, 0x2E0, 0x2E4, 0x2E8, 0x32C, 0x338, 0x3DC};

static_assert([] { size_t n = 0; for (const auto& sp : k_cam_spans) n += sp.size; return n; }() <= 0x1C0);

static void keep_camera_valid(void* cam) {
    static uint8_t  s_good[0x1C0];
    static uint8_t  s_good_view[k_view_span.size];
    static void*    s_good_cam = nullptr;
    static uint64_t s_last_log_ms = 0;
    __try {
        auto* c = static_cast<uint8_t*>(cam);
        auto at = [&](size_t off) { return reinterpret_cast<float*>(c + off); };
        bool ok = true;
        for (uint16_t off : k_cam_checks) ok = ok && std::isfinite(*at(off));
        uint8_t* g = s_good;
        auto* view = *reinterpret_cast<uint8_t**>(c + 0x380);
        if (ok) {
            for (const auto& sp : k_cam_spans) { memcpy(g, c + sp.off, sp.size); g += sp.size; }
            memcpy(s_good_view, view + k_view_span.off, k_view_span.size);
            s_good_cam = cam;
            return;
        }
        if (GetTickCount64() - s_last_log_ms >= 10000) {
            s_last_log_ms = GetTickCount64();
            LOG_WARN("Camera INVALID, returning to the last good view: eye=(%f,%f,%f) look=(%f,%f,%f) att=%p", *at(0x2E0), *at(0x2E4), *at(0x2E8),
                     *at(0x200), *at(0x204), *at(0x208), *reinterpret_cast<void**>(c + 0x408));
        }
        if (s_good_cam != cam) return;
        if (*reinterpret_cast<void**>(c + 0x408)) // stop following through the engine's own setter
            reinterpret_cast<void(__fastcall*)(void*, void*)>((*reinterpret_cast<void***>(cam))[0x58 / 8])(cam, nullptr);
        for (const auto& sp : k_cam_spans) { memcpy(c + sp.off, g, sp.size); g += sp.size; }
        memcpy(view + k_view_span.off, s_good_view, k_view_span.size);
        memset(c + 0x230, 0, 0x20); // no leftover speed
        *at(0x41C) = 0.0f;
        c[0x4A8] = 0;               // the engine's own "restart smoothing" value
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall Detour_CameraTick(void* cam, float dt) {
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    smooth_units::before_camera_tick(cam);
    auto orig = reinterpret_cast<FloatTick_t>(g_hk_camera_tick.trampoline);
    orig(cam, dt);
    if (coop::LockstepManager::instance().is_lockstep_active()) keep_camera_valid(cam);
}

void __fastcall Detour_MapeffTick(void* mapeff, float dt) {
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    auto orig = reinterpret_cast<FloatTick_t>(g_hk_mapeff_tick.trampoline);
    orig(mapeff, dt);
}

void* battle_objman() {
    void* ct = g_ctrltimer;
    return ct ? *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ct) + 0x60) : nullptr;
}

void __fastcall Detour_InputTick(void* inp, float dt) {
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    auto orig = reinterpret_cast<FloatTick_t>(g_hk_input_tick.trampoline);
    local_rng::Scope guard(battle_objman(), g_outer_lockstep_armed.load() && !tl_in_lockstep_tick, false, "input");
    orig(inp, dt);
}

void __fastcall Detour_AudioOnActivate(void* audioman, uint8_t active) {
    if (g_is_tacgame.load() && is_coop_keepalive_active() && active == 0) {
        if (!g_audio_mute_blocked_logged.exchange(true)) {
            LOG_INFO("Blocked Co-op i_audioman::on_activate(0) mute/StopEngine attempt -> keeping XAudio2 active!");
        }
        active = 1;
    }
    auto orig = reinterpret_cast<AudioActivate_t>(g_hk_audio_on_activate.trampoline);
    orig(audioman, active);
}

void __fastcall Detour_AudioTick(void* audioman, float dt) {
    // 1. In Co-op, never starve XAudio2 during Deployment, Pause, or render-only wait frames
    //    (base_main passes TrackState->visual_dt = 0.0f while paused, which freezes i_audioman's
    //     1/60s accumulator & startup fade-in ramp at 0.0!). Always feed real wall-clock render dt.
    if (g_outer_lockstep_armed.load()) {
        dt = g_real_render_dt.load();
    }
    // 2. If i_audioman was deactivated before our on_activate hook attached, restore XAudio2 immediately!
    AudioDiagState st{};
    bool got_st = seh_read_audioman_state(audioman, &st);
    if (got_st && g_is_tacgame.load() && is_coop_keepalive_active() && st.initialized && !st.is_active) {
        LOG_INFO("i_audioman was inactive at tick (vol=%.2f fade=%.2f) -> restarting XAudio2 via on_activate(1)!",
                 st.global_vol, st.fade_cur);
        auto orig_act = reinterpret_cast<AudioActivate_t>(g_hk_audio_on_activate.trampoline);
        if (orig_act) orig_act(audioman, 1);
        got_st = seh_read_audioman_state(audioman, &st);
    }
    auto orig = reinterpret_cast<FloatTick_t>(g_hk_audio_tick.trampoline);
    orig(audioman, dt);

    if (got_st && st.initialized) {
        if (!g_audio_diag_init_logged.exchange(true)) {
            seh_read_audioman_state(audioman, &st);
            LOG_INFO("i_audioman live (init): active=%u snd=%u vol=%.2f fade=%.2f rate=%.2f voices=%u xaudio2=%p dt=%.4f",
                     st.is_active, st.sound_enabled, st.global_vol, st.fade_cur, st.fade_rate, st.voices, st.xaudio2, dt);
        } else if (!g_audio_diag_faded_logged.load() && st.fade_cur >= 0.99f && !g_audio_diag_faded_logged.exchange(true)) {
            seh_read_audioman_state(audioman, &st);
            LOG_INFO("i_audioman live (faded-in): active=%u snd=%u vol=%.2f fade=%.2f rate=%.2f voices=%u xaudio2=%p dt=%.4f",
                     st.is_active, st.sound_enabled, st.global_vol, st.fade_cur, st.fade_rate, st.voices, st.xaudio2, dt);
        } else if (g_battle_phase_started.load() && !g_audio_diag_battle_logged.exchange(true)) {
            seh_read_audioman_state(audioman, &st);
            LOG_INFO("i_audioman live (battle): active=%u snd=%u vol=%.2f fade=%.2f rate=%.2f voices=%u xaudio2=%p dt=%.4f",
                     st.is_active, st.sound_enabled, st.global_vol, st.fade_cur, st.fade_rate, st.voices, st.xaudio2, dt);
        }
    }
}

// The engine draws the track links first and i_pileff::tick then empties the list, while adv_physic only submits links
// during a turn. In lockstep the list is therefore emptied at the start of a frame instead (begin_track_frame):
// emptying it right after the turn's own draw left every following frame without tracks.
std::atomic<void*> g_pileff_live{nullptr}; // set by the tick, so only valid for the very next frame

void __fastcall Detour_PileffTick(void* pileff, void* tick_ev) {
    if (!g_outer_lockstep_armed.load()) {
        reinterpret_cast<PileffTick_t>(g_hk_pileff_tick.trampoline)(pileff, tick_ev);
        return;
    }
    g_pileff_live.store(pileff);
    if (!tl_frame_had_turn) smooth_units::redraw_tracers();
}

bool seh_clear_tracks(void* pileff) {
    __try {
        reinterpret_cast<PileffTick_t>(g_hk_pileff_tick.trampoline)(pileff, nullptr); // does not read the event
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// After smooth_units::on_frame, before the frame is simulated or drawn.
void begin_track_frame(bool had_turn) {
    void* pileff = g_pileff_live.exchange(nullptr);
    if (!pileff || !g_hk_pileff_tick.trampoline) return;
    if (!had_turn && !smooth_units::active()) return; // keep drawing the last turn's links
    if (seh_clear_tracks(pileff) && !had_turn) smooth_units::resubmit_tracks(pileff);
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

// Host only. Once both players are ready, wait until a turn executed after that has been compared on both PCs
// (so moves still in flight are included), then start only if every unit stands in the same place on both.
// Readying up again after a refusal starts anyway, so a difference can never trap the players in deployment.
static bool host_may_start_battle(bool triggered) {
    static bool s_waiting = false, s_refused = false;
    static uint32_t s_from_turn = 0;
    static uint64_t s_since = 0;
    auto& ls = coop::LockstepManager::instance();
    if (triggered) {
        s_waiting = true;
        s_from_turn = ls.get_hud_snapshot().current_turn;
        s_since = GetTickCount64();
    }
    if (!s_waiting) return false;
    const auto m = diag_capture::unit_match();
    if (m.turn < s_from_turn + 10) {
        if (GetTickCount64() - s_since < 5000) return false;
        LOG_WARN("Deployment check: no comparison with partner within 5 s (last compared turn %u); starting unchecked", m.turn);
        s_waiting = false;
        return true;
    }
    s_waiting = false;
    if (m.differ && !s_refused) {
        s_refused = true;
        LOG_WARN("Deployment check FAILED on turn %u: units stand in different places; holding battle start", m.turn);
        ls.reject_battle_start();
        return false;
    }
    LOG_INFO("Deployment check on turn %u: %s", m.turn, m.differ ? "still different, starting anyway at the players' request" : "both PCs match");
    s_refused = false;
    return true;
}

void __fastcall Detour_InterfUpdate(void* intereff, float dt) {
    if (!g_basic_sound_hooked.load()) {
        ensure_late_module_hooks();
    }
    if (g_intereff != intereff) {
        g_intereff = intereff;
        LOG_INFO("Captured i_intereff=%p on Frame-1 update", intereff);
        ensure_tactics_vt_hooked(intereff);
        place_sync::install(intereff, g_adv_interf);
        void* ct = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_CTRLTIMER);
        ensure_ctrltimer_vt_hooked(ct);
        coop::LockstepManager::instance().on_battle_loaded();
        arm_outer_lockstep_if_ready();
        engage_path_lockstep_barrier();
    }
    if (g_is_tacgame.load() && is_coop_keepalive_active() && !g_audio_activate_ensured.exchange(true)) {
        HWND hw = g_game_hwnd.load();
        if (hw) {
            PostMessageA(hw, WM_ACTIVATEAPP, TRUE, 0);
        }
    }
    auto& ls = coop::LockstepManager::instance();
    auto snap = ls.get_hud_snapshot();
    if ((!snap.bridge_connected || snap.peer_dropped_mid_battle) && g_outer_lockstep_armed.load()) {
        // User disconnected Co-op from F6 menu, bridge exited, OR partner dropped mid-battle ->
        // unpark PathThread & restore native Single-Player clock cleanly (zero freeze/crash)!
        disarm_outer_lockstep_for_sp();
    } else if (g_path_lockstep_barrier.load() && ls.has_lockstep_ever_activated() && !ls.is_lockstep_active()) {
        // Peer disconnected mid-battle -> immediately unpark PathThread so adv_game never hangs 30s!
        release_path_lockstep_barrier();
    } else {
        arm_outer_lockstep_if_ready();
    }
    if (ls.is_host() && host_may_start_battle(ls.consume_pending_start_battle_trigger())) {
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
    // +0x1009 also means "deployment is on" for the whole interface (place/order mode, cursor, dragging), so hide it only
    // while the digging step can run (+0x100A, or +0xEF4 == 3 which sets it later in the same update). Hiding it on every wait frame during
    // deployment kept switching the interface out of placement mode.
    const bool digging = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + 0x100A) != 0 ||
                         *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(intereff) + 0xEF4) == 3;
    const bool no_turn = g_outer_lockstep_armed.load() && (!tl_frame_had_turn || g_pending_turn.paused);
    const bool mask_dig = digging && no_turn;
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
    if (!no_turn && saved_dig && g_outer_lockstep_armed.load()) {
        uint8_t* f100a = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + 0x100A);
        if (*f100a) wait_sub210();
    }
    {
        local_rng::Scope guard(battle_objman(), g_outer_lockstep_armed.load(), !no_turn, "interface");
        orig(intereff, dt);
    }
    if (!no_turn && g_outer_lockstep_armed.load() && (*dig_active || saved_dig)) {
        wait_sub210();
    }
    if (mask_dig && saved_dig) {
        *dig_active = saved_dig;
    }
    // Keep i_audioman's 3D master fade_rate (+1.0 / -1.0) in sync with pause/phase/map state!
    // In Co-op, Detour_CtrltimerTick updates *paused_ptr directly and replays DT3d sub=2 while
    // paused=1, bypassing adv_interf's unpause handler and otherwise stranding fade_rate at -1.0!
    if (g_adv_interf && (g_outer_lockstep_armed.load() || g_sp_fallback_permanent.load())) {
        using UpdateAudioFade_t = void(__fastcall*)(void*);
        auto update_fade = reinterpret_cast<UpdateAudioFade_t>(g_adv_interf + rva::INTERF_UPDATE_AUDIO_FADE);
        // The game mutes 3D sound while the in-game menu (+0x1005) is open, assuming the battle is paused. In co-op it can
        // keep running behind the menu, so let only pause, map and phase decide.
        uint8_t* menu_open = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + 0x1005);
        const uint8_t saved_menu = *menu_open;
        if (g_outer_lockstep_armed.load()) *menu_open = 0;
        update_fade(intereff);
        *menu_open = saved_menu;
    }
    // Sample live camera, tactical map, selected/claimed units, and ping hotkeys on the main thread
    update_diegetic_coop_scene(intereff, g_game_hwnd.load());
}

uint8_t __fastcall Detour_DoEndPlacement(void* intereff) {
    g_intereff = intereff;
    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        LOG_INFO("Intercepted local End Placement in Co-op -> toggling deploy ready (waiting for both players)");
        coop::LockstepManager::instance().request_deploy_ready();
        return 0; // Executed synchronously via StartBattleGo + DT3d replay_event once both peers are ready!
    }
    auto orig = reinterpret_cast<PhaseFn_t>(g_hk_end_placement.trampoline);
    return orig(intereff);
}

uint8_t __fastcall Detour_DoStartBattle(void* intereff) {
    g_intereff = intereff;
    uint8_t replaying = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(intereff) + rva::INTERF_OFF_REPLAYING_FLAG);
    if (coop::LockstepManager::instance().is_lockstep_active() && !replaying && !tl_in_lockstep_tick) {
        LOG_INFO("Intercepted local Start Battle in Co-op -> toggling deploy ready (waiting for both players)");
        coop::LockstepManager::instance().request_deploy_ready();
        return 0;
    }
    auto orig = reinterpret_cast<PhaseFn_t>(g_hk_start_battle.trampoline);
    uint8_t r = orig(intereff);
    if (r) {
        g_battle_phase_started.store(true);
    }
    return r;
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
    std::string cmd_lower = cmd;
    for (char& ch : cmd_lower) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    LOG_INFO("base_shell CreateProcessA: app=%s cmd=%s",
             lpApplicationName ? lpApplicationName : "(null)", cmd.c_str());
    g_last_tac_cmdline = cmd;

    // ONLY when Host opgame is spawning tacgame (never when tacgame returns to opgame!),
    // enforce Pre-Battle agreement gate (auto-pass when 100% green; require visual review on diff!)
    // and stream tacgame_image.cfgpack to Client BEFORE launching!
    if (cmd_lower.find("tacgame") != std::string::npos) {
        auto& ls = coop::LockstepManager::instance();
        auto snap = ls.get_hud_snapshot();
        // The battle inherits this and waits for the bridge pipe while it loads; without it, the pipe often connected
        // a few ms after ThreadPoolInit and the battle ran without any sync fixes (see Detour_ThreadPoolInit).
        SetEnvironmentVariableA(COOP_LAUNCH_ENV, snap.bridge_connected ? "1" : nullptr);
        if (snap.bridge_connected && snap.peer_connected && snap.is_host) {
            if (!ls.is_prebattle_cleared()) {
                {
                    std::lock_guard<std::mutex> lk(g_pending_launch_mtx);
                    g_pending_tac_app = lpApplicationName ? lpApplicationName : "";
                    g_pending_tac_cmd = cmd;
                    g_has_pending_tac_launch = true;
                }
                LOG_WARN("Pre-Battle gate held Host tacgame launch (settings/mods differ & not mutually agreed) -> opening review UI on both PCs!");
                ls.send_prebattle_action(proto::PB_ACT_REQUEST_REVIEW);
                SetLastError(ERROR_CANCELLED);
                return FALSE;
            }
            {
                std::lock_guard<std::mutex> lk(g_pending_launch_mtx);
                g_has_pending_tac_launch = false;
            }
            ls.send_prebattle_action(proto::PB_ACT_CLEAR_REVIEW);
            ls.on_host_launching_tacgame(
                "data\\common\\shared\\config\\tacgame_image.cfgpack", 0);
        }
    }

    const BOOL launched = g_orig_CreateProcessA(lpApplicationName, lpCommandLine, lpProcessAttributes, lpThreadAttributes,
                                                bInheritHandles, dwCreationFlags, lpEnvironment, lpCurrentDirectory,
                                                lpStartupInfo, lpProcessInformation);
    // Battle over, menu starting: the bridge pipe takes one client, and this process can need a long time to close
    // (38 s seen), during which the menu could not connect and pressing Host only started useless extra bridges.
    if (launched && g_is_tacgame.load() && cmd_lower.find("opgame") != std::string::npos) {
        coop::LockstepManager::instance().release_bridge();
        LOG_INFO("Battle finished: co-op connection handed back to the menu");
    }
    return launched;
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
    g_basic_game = reinterpret_cast<uintptr_t>(h_bgame);
    plugin_host::notify_battle_init(g_adv_game);

    out_is_tacgame = (h_interf != nullptr);
    init_winpos_from_env(out_is_tacgame);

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
            hook_iat_entry(h_shell, "KERNEL32.dll", "CreateFileA",
                           reinterpret_cast<void*>(&Detour_ShellCreateFileA),
                           reinterpret_cast<void**>(&g_orig_ShellCreateFileA));
            hook_iat_entry(h_shell, "api-ms-win-crt-utility-l1-1-0.dll", "rand",
                           reinterpret_cast<void*>(&Detour_BaseShellRand),
                           reinterpret_cast<void**>(&g_orig_BaseShellRand));
        }
    }
    if (h_main) {
        hook_iat_entry(h_main, "USER32.dll", "RegisterClassExA",
                       reinterpret_cast<void*>(&Detour_MainRegisterClassExA),
                       reinterpret_cast<void**>(&g_orig_MainRegisterClassExA));
        hook_iat_entry(h_main, "USER32.dll", "CreateWindowExA",
                       reinterpret_cast<void*>(&Detour_MainCreateWindowExA),
                       reinterpret_cast<void**>(&g_orig_MainCreateWindowExA));
        hook_iat_entry(h_main, "USER32.dll", "DispatchMessageA",
                       reinterpret_cast<void*>(&Detour_MainDispatchMessageA),
                       reinterpret_cast<void**>(&g_orig_MainDispatchMessageA));
        hook_iat_entry(h_main, "USER32.dll", "GetMonitorInfoA",
                       reinterpret_cast<void*>(&Detour_MainGetMonitorInfoA),
                       reinterpret_cast<void**>(&g_orig_MainGetMonitorInfoA));
        hook_iat_entry(h_main, "USER32.dll", "GetSystemMetrics",
                       reinterpret_cast<void*>(&Detour_MainGetSystemMetrics),
                       reinterpret_cast<void**>(&g_orig_MainGetSystemMetrics));
        hook_iat_entry(h_main, "USER32.dll", "GetForegroundWindow",
                       reinterpret_cast<void*>(&Detour_MainGetForegroundWindow),
                       reinterpret_cast<void**>(&g_orig_GetForegroundWindow));
        hook_iat_entry(h_main, "USER32.dll", "GetFocus",
                       reinterpret_cast<void*>(&Detour_MainGetFocus),
                       reinterpret_cast<void**>(&g_orig_MainGetFocus));
        hook_iat_entry(h_main, "USER32.dll", "SetWindowPos",
                       reinterpret_cast<void*>(&Detour_MainSetWindowPos),
                       reinterpret_cast<void**>(&g_orig_MainSetWindowPos));
        hook_iat_entry(h_main, "USER32.dll", "MoveWindow",
                       reinterpret_cast<void*>(&Detour_MainMoveWindow),
                       reinterpret_cast<void**>(&g_orig_MainMoveWindow));
        hook_iat_entry(h_main, "USER32.dll", "GetAsyncKeyState",
                       reinterpret_cast<void*>(&Detour_MainGetAsyncKeyState),
                       reinterpret_cast<void**>(&g_orig_MainGetAsyncKeyState));
        hook_iat_entry(h_main, "USER32.dll", "GetKeyboardState",
                       reinterpret_cast<void*>(&Detour_MainGetKeyboardState),
                       reinterpret_cast<void**>(&g_orig_MainGetKeyboardState));
        if (out_is_tacgame) {
            hook_env_pop_turret_vtable(g_base_main);
            hook_iat_entry(h_main, "KERNEL32.dll", "CreateFileA",
                           reinterpret_cast<void*>(&Detour_MainCreateFileA),
                           reinterpret_cast<void**>(&g_orig_MainCreateFileA));
            hook_iat_entry(h_main, "KERNEL32.dll", "QueryPerformanceCounter",
                           reinterpret_cast<void*>(&Detour_BaseMainQPC),
                           reinterpret_cast<void**>(&g_orig_BaseMainQPC));
        }
    }
    ensure_late_module_hooks();
    if (h_physic && out_is_tacgame) {
        if (coop::LockstepManager::instance().get_hud_snapshot().bridge_connected) {
            apply_physic_ptrhash_patches(reinterpret_cast<uintptr_t>(h_physic));
            tree_order::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("basic_physic.codelib")));
            smoke_sync::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("adv_render.codelib")));
            shared_camera::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("basic_render.codelib")), reinterpret_cast<uintptr_t>(GetModuleHandleA("adv_render.codelib")),
                                   reinterpret_cast<uintptr_t>(h_physic));
            aircraft_order::install(reinterpret_cast<uintptr_t>(h_physic));
            track_belt::install(reinterpret_cast<uintptr_t>(h_physic));
            approx_math::apply(); clean_memory::install(); ignore_saved_layout();
        }
        hook_iat_entry(h_physic, "KERNEL32.dll", "GetTickCount",
                       reinterpret_cast<void*>(&Detour_AdvPhysicGetTickCount),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicGetTickCount));
        hook_iat_entry(h_physic, "KERNEL32.dll", "QueryPerformanceCounter",
                       reinterpret_cast<void*>(&Detour_AdvPhysicQPC),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicQPC));
        hook_iat_entry(h_physic, "MSVCP140.dll", "_Query_perf_counter",
                       reinterpret_cast<void*>(&Detour_AdvPhysicMsvcpQpc),
                       reinterpret_cast<void**>(&g_orig_AdvPhysicMsvcpQpc));
        g_adv_physic = reinterpret_cast<uintptr_t>(h_physic);
        ok &= hook::install_inline(
            g_hk_human_voice_tick,
            reinterpret_cast<void*>(g_adv_physic + rva::PHYSIC_HUMAN_VOICE_TICK),
            reinterpret_cast<void*>(&Detour_HumanVoiceTick), 18);
        ok &= hook::install_inline(
            g_hk_vehicle_wheel_fx,
            reinterpret_cast<void*>(g_adv_physic + rva::PHYSIC_VEHICLE_WHEEL_FX),
            reinterpret_cast<void*>(&Detour_VehicleWheelFx), 15);
        ok &= hook::install_inline(
            g_hk_wheel_dust,
            reinterpret_cast<void*>(g_adv_physic + rva::PHYSIC_WHEEL_DUST),
            reinterpret_cast<void*>(&Detour_WheelDust), 19);
        ok &= hook::install_inline(
            g_hk_human_sway_tick,
            reinterpret_cast<void*>(g_adv_physic + rva::PHYSIC_HUMAN_SWAY_TICK),
            reinterpret_cast<void*>(&Detour_HumanSwayTick), 15);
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
        hook_iat_entry(h_bgame, "USER32.dll", "GetAsyncKeyState",
                       reinterpret_cast<void*>(&Detour_BasicGameGetAsyncKeyState),
                       reinterpret_cast<void**>(&g_orig_BasicGameGetAsyncKeyState));
        hook_iat_entry(h_bgame, "USER32.dll", "GetKeyboardState",
                       reinterpret_cast<void*>(&Detour_BasicGameGetKeyboardState),
                       reinterpret_cast<void**>(&g_orig_BasicGameGetKeyboardState));
        ok &= hook::install_inline(
            g_hk_hider_tick,
            reinterpret_cast<void*>(g_basic_game + rva::BASIC_GAME_HIDER_TICK),
            reinterpret_cast<void*>(&Detour_HiderTick), 16);
        if (HMODULE h_brend = GetModuleHandleA("basic_render.codelib")) {
            // movss xmm1,[rcx+170h] / xorps xmm0,xmm0 / comiss xmm1,xmm0
            static const uint8_t kFader[14] = {0xF3,0x0F,0x10,0x89,0x70,0x01,0x00,0x00, 0x0F,0x57,0xC0, 0x0F,0x2F,0xC8};
            auto* fader_tick = reinterpret_cast<uint8_t*>(h_brend) + rva::BASIC_RENDER_FADER_TICK;
            if (memcmp(fader_tick, kFader, sizeof(kFader)) == 0) {
                ok &= hook::install_inline(g_hk_fader_tick, fader_tick, reinterpret_cast<void*>(&Detour_FaderTick), 14);
            } else {
                LOG_WARN("i_fader tick prologue mismatch at basic_render+0x39E90; fade fix disabled");
            }
        } else {
            LOG_WARN("basic_render.codelib not loaded; fade fix disabled");
        }
        // Patch 10-byte i_cursor tick thunk + 6B int3 pad (16B total) to drive tooltip hover timer at native FPS
        {
            auto* thunk = reinterpret_cast<uint8_t*>(g_basic_game + rva::BASIC_GAME_CURSOR_TICK_THUNK);
            static const uint8_t kCursorThunkExpected[10] = {0xF3,0x0F,0x10,0x4A,0x10, 0xE9,0xC6,0xD1,0xFF,0xFF};
            if (memcmp(thunk, kCursorThunkExpected, sizeof(kCursorThunkExpected)) == 0) {
                ok &= hook::install_inline(
                    g_hk_cursor_thunk,
                    thunk,
                    reinterpret_cast<void*>(&Detour_CursorTickThunk), 14);
            } else {
                LOG_WARN("Skipped i_cursor tick thunk hook (byte mismatch at basic_game+0x111700)");
            }
        }
        ok &= hook::install_inline(
            g_hk_camera_tick,
            reinterpret_cast<void*>(g_basic_game + rva::BASIC_GAME_CAMERA_TICK),
            reinterpret_cast<void*>(&Detour_CameraTick), 14);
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
            g_hk_pileff_tick,
            reinterpret_cast<void*>(g_adv_game + rva::GAME_PILEFF_TICK),
            reinterpret_cast<void*>(&Detour_PileffTick), 17);
        ok &= hook::install_inline(
            g_hk_animch_update,
            reinterpret_cast<void*>(g_adv_game + rva::GAME_ANIMCH_UPDATE),
            reinterpret_cast<void*>(&Detour_AnimchUpdate), 16);
        ok &= hook::install_inline(
            g_hk_squad_voice_tick,
            reinterpret_cast<void*>(g_adv_game + rva::GAME_SQUAD_VOICE_TICK),
            reinterpret_cast<void*>(&Detour_SquadVoiceTick), 15);
        smooth_units::install(reinterpret_cast<uintptr_t>(GetModuleHandleA("basic_render.codelib")),
                              reinterpret_cast<uintptr_t>(GetModuleHandleA("adv_render.codelib")), g_adv_game, g_basic_game);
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
        // NOTE: Keep adv_interf wall-clock QPC untouched so UI/hover/tooltip/menu timers never freeze on pause or WAN sync!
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
            g_hk_interf_ui_timer,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_UI_TIMER_TICK),
            reinterpret_cast<void*>(&Detour_InterfUiTimerTick), 16);
        ok &= hook::install_inline(
            g_hk_interf_update,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_FRAME_UPDATE),
            reinterpret_cast<void*>(&Detour_InterfUpdate), 18);
        ok &= hook::install_inline(
            g_hk_order_paths,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_ORDER_PATHS),
            reinterpret_cast<void*>(&Detour_OrderPaths), 15);
        ok &= hook::install_inline(
            g_hk_mapeff_tick,
            reinterpret_cast<void*>(g_adv_interf + rva::INTERF_MAPEFF_TICK),
            reinterpret_cast<void*>(&Detour_MapeffTick), 15);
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
    restore_saved_layout();
    tree_order::remove();
    smoke_sync::remove();
    aircraft_order::remove();
    track_belt::remove();
    shared_camera::remove();
    clean_memory::remove();
    approx_math::remove();
    unhook_env_pop_turret_vtable(g_base_main);
    hook::remove_inline(g_hk_squad_voice_tick);
    g_squad_voice_lcg_init = false;
    hook::remove_inline(g_hk_human_voice_tick);
    hook::remove_inline(g_hk_wheel_dust);
    hook::remove_inline(g_hk_vehicle_wheel_fx);
    hook::remove_inline(g_hk_human_sway_tick);
    AcquireSRWLockExclusive(&g_voice_lcg_lock);
    g_voice_lcg_map.clear();
    ReleaseSRWLockExclusive(&g_voice_lcg_lock);
    hook::remove_inline(g_hk_audio_tick);
    hook::remove_inline(g_hk_audio_on_activate);
    hook::remove_inline(g_hk_input_tick);
    hook::remove_inline(g_hk_mapeff_tick);
    hook::remove_inline(g_hk_order_paths);
    hook::remove_inline(g_hk_interf_ui_timer);
    hook::remove_inline(g_hk_cursor_thunk);
    hook::remove_inline(g_hk_hider_tick);
    hook::remove_inline(g_hk_camera_tick);
    hook::remove_inline(g_hk_pileff_tick);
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

void ensure_late_module_hooks() {
    if (!g_basic_render_hooked.load()) {
        if (HMODULE h_rend = GetModuleHandleA("basic_render.codelib")) {
            if (!g_basic_render_hooked.exchange(true)) {
                hook_iat_entry(h_rend, "USER32.dll", "GetMonitorInfoA",
                               reinterpret_cast<void*>(&Detour_RendGetMonitorInfoA),
                               reinterpret_cast<void**>(&g_orig_RendGetMonitorInfoA));
                hook_iat_entry(h_rend, "USER32.dll", "GetSystemMetrics",
                               reinterpret_cast<void*>(&Detour_RendGetSystemMetrics),
                               reinterpret_cast<void**>(&g_orig_RendGetSystemMetrics));
                hook_iat_entry(h_rend, "USER32.dll", "EnumDisplaySettingsA",
                               reinterpret_cast<void*>(&Detour_RendEnumDisplaySettingsA),
                               reinterpret_cast<void**>(&g_orig_RendEnumDisplayA));
                hook_iat_entry(h_rend, "USER32.dll", "SetWindowPos",
                               reinterpret_cast<void*>(&Detour_RendSetWindowPos),
                               reinterpret_cast<void**>(&g_orig_RendSetWindowPos));
                LOG_INFO("Hooked basic_render.codelib native window/monitor IAT");
            }
        }
    }
    if (!g_basic_input_hooked.load()) {
        if (HMODULE h_inp = GetModuleHandleA("basic_input.codelib")) {
            if (!g_basic_input_hooked.exchange(true)) {
                hook_iat_entry(h_inp, "USER32.dll", "ClipCursor",
                               reinterpret_cast<void*>(&Detour_InputClipCursor),
                               reinterpret_cast<void**>(&g_orig_InputClipCursor));
                hook_iat_entry(h_inp, "USER32.dll", "SetCursorPos",
                               reinterpret_cast<void*>(&Detour_InputSetCursorPos),
                               reinterpret_cast<void**>(&g_orig_InputSetCursorPos));
                hook_iat_entry(h_inp, "USER32.dll", "GetAsyncKeyState",
                               reinterpret_cast<void*>(&Detour_InputGetAsyncKeyState),
                               reinterpret_cast<void**>(&g_orig_InputGetAsyncKeyState));
                hook_iat_entry(h_inp, "USER32.dll", "GetRawInputData",
                               reinterpret_cast<void*>(&Detour_InputGetRawInputData),
                               reinterpret_cast<void**>(&g_orig_InputGetRawInputData));
                hook_iat_entry(h_inp, "USER32.dll", "GetRawInputBuffer",
                               reinterpret_cast<void*>(&Detour_InputGetRawInputBuffer),
                               reinterpret_cast<void**>(&g_orig_InputGetRawInputBuf));
                if (g_is_tacgame.load()) {
                    hook::install_inline(
                        g_hk_input_tick,
                        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(h_inp) + rva::BASIC_INPUT_TICK),
                        reinterpret_cast<void*>(&Detour_InputTick), 16);
                }
                LOG_INFO("Hooked basic_input.codelib focus-gated input, ClipCursor & smooth dt");
            }
        }
    }
    if (!g_basic_sound_hooked.load()) {
        if (HMODULE h_snd = GetModuleHandleA("basic_sound.codelib")) {
            if (!g_basic_sound_hooked.exchange(true)) {
                if (g_is_tacgame.load()) {
                    uintptr_t snd_base = reinterpret_cast<uintptr_t>(h_snd);
                    bool ok_act = hook::install_inline(
                        g_hk_audio_on_activate,
                        reinterpret_cast<void*>(snd_base + rva::BASIC_SOUND_ON_ACTIVATE),
                        reinterpret_cast<void*>(&Detour_AudioOnActivate), 16);
                    bool ok_tick = hook::install_inline(
                        g_hk_audio_tick,
                        reinterpret_cast<void*>(snd_base + rva::BASIC_SOUND_TICK),
                        reinterpret_cast<void*>(&Detour_AudioTick), 14);
                    LOG_INFO("Hooked basic_sound.codelib (on_activate=%s, tick=%s) for Co-op audio keepalive & real-dt",
                             ok_act ? "OK" : "FAIL", ok_tick ? "OK" : "FAIL");
                }
            }
        }
    }
}

void set_game_hwnd(void* hwnd) {
    g_game_hwnd.store(static_cast<HWND>(hwnd));
}

void* get_real_foreground_window() {
    return static_cast<void*>(get_real_fg_hwnd());
}

bool is_split_window_mode() {
    return g_has_winpos.load();
}

bool get_diegetic_scene(DiegeticScene& out) {
    std::lock_guard<std::mutex> lk(g_diegetic_mtx);
    if (!g_diegetic_scene.valid) return false;
    out = g_diegetic_scene;
    return true;
}

bool in_lockstep_tick() { return tl_in_lockstep_tick; }

bool is_battle_phase_started() {
    return g_battle_phase_started.load();
}

bool has_pending_host_battle_launch() {
    std::lock_guard<std::mutex> lk(g_pending_launch_mtx);
    return g_has_pending_tac_launch;
}

bool launch_pending_host_battle(bool force_bypass) {
    auto& ls = coop::LockstepManager::instance();
    if (!force_bypass && !ls.is_prebattle_cleared()) {
        return false;
    }
    std::string app, cmd;
    {
        std::lock_guard<std::mutex> lk(g_pending_launch_mtx);
        if (!g_has_pending_tac_launch || g_pending_tac_cmd.empty()) return false;
        app = g_pending_tac_app;
        cmd = g_pending_tac_cmd;
        g_has_pending_tac_launch = false;
    }
    LOG_INFO("Host resuming gated tacgame launch (force=%d): %s", force_bypass ? 1 : 0, cmd.c_str());
    ls.send_prebattle_action(proto::PB_ACT_CLEAR_REVIEW);
    ls.on_host_launching_tacgame("data\\common\\shared\\config\\tacgame_image.cfgpack", 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');
    BOOL ok = g_orig_CreateProcessA
        ? g_orig_CreateProcessA(app.empty() ? nullptr : app.c_str(), cmd_buf.data(),
                                nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)
        : ::CreateProcessA(app.empty() ? nullptr : app.c_str(), cmd_buf.data(),
                           nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        // Cleanly close Host opgame so newly spawned tacgame takes over the pipe cleanly!
        ls.shutdown();
        HWND h = g_game_hwnd.load();
        if (h && IsWindow(h)) PostMessageA(h, WM_CLOSE, 0, 0);
        Sleep(200);
        ExitProcess(0);
    }
    LOG_ERROR("Host resumed CreateProcessA failed (err=%lu)", GetLastError());
    return false;
}

void poll_background_actions() {
    // When Client bridge completes tacgame_image.cfgpack handoff while Client is in opgame,
    // cleanly release the IPC pipe and exit opgame so the auto-launched tacgame attaches cleanly!
    if (coop::LockstepManager::instance().consume_pending_client_tac_launch()) {
        LOG_INFO("Client opgame releasing bridge pipe & closing for incoming tacgame handoff!");
        coop::LockstepManager::instance().shutdown();
        HWND h = g_game_hwnd.load();
        if (h && IsWindow(h)) {
            PostMessageA(h, WM_CLOSE, 0, 0);
        }
        Sleep(300);
        ExitProcess(0);
    }
}

} // namespace gtmf::engine
