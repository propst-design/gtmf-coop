#pragma once
#include <cstdint>
#include <vector>
#include "lockstep.h"

namespace gtmf::engine {

// Verified RVAs for GRAVITECH3 ver. 6.00 (Build Sep 20 2024 16:43:17 final release, x64)
namespace rva {
    // base_shell.codelib
    constexpr uintptr_t SHELL_THREADPOOL_INIT     = 0x0AEB0; // stolen = 15 bytes (edx = num_threads)
    constexpr uintptr_t SHELL_SET_BATTLE_SEED     = 0x19C20; // stolen = 15 bytes

    // base_main.codelib
    constexpr uintptr_t MAIN_GET_TRACK_STATE      = 0x08910; // TrackState* ()
    constexpr uintptr_t MAIN_CTRLTIMER_TICK       = 0x0DA80; // stolen = 16 bytes
    constexpr uintptr_t MAIN_ENV_GET_BLOOD        = 0x17970; // uint8_t (i_env*) -> [env+0x163F]
    constexpr uintptr_t MAIN_ENV_GET_POP_TURRET   = 0x17980; // uint8_t (i_env*) -> [env+0x1640]
    constexpr uintptr_t MAIN_READ_TRACK_FRAME     = 0x096B0; // stolen = 19 bytes (DT3 outer frame_dt pump!)
    constexpr uintptr_t MAIN_TRACK_START          = 0x08B10; // stolen = 15; bool (TrackState*, ctrltimer, path, battle, build)
    constexpr uintptr_t MAIN_ENV_VTABLE           = 0x47E20; // i_env vtable (+0x20=get_blood, +0x28=get_pop_turret)
    constexpr size_t    ENV_VT_GET_BLOOD          = 0x20;
    constexpr size_t    ENV_VT_GET_POP_TURRET     = 0x28;
    constexpr uintptr_t MAIN_ENV_GET_HORIZON      = 0x17990; // int (i_env*) -> clamp([env+0x1550] ext_horizont + [env+0x1554], 0, 3)
    constexpr size_t    ENV_VT_GET_HORIZON        = 0x30;
    constexpr size_t    ENV_OFF_HORIZON_SHIFT     = 0x1554;
    constexpr size_t    CTRLTIMER_VT_SET_SPEED    = 0x18;
    constexpr size_t    CTRLTIMER_VT_SET_PAUSED   = 0x28;
    constexpr size_t    CTRLTIMER_VT_GET_MODE     = 0x40;
    constexpr size_t    CTRLTIMER_VT_RECORD_EVENT = 0x48;
    constexpr size_t    CTRLTIMER_VT_TRACK_CAMERA = 0x58; // bool (this, float xyz_zoom[4])

    // i_objman vtable
    constexpr size_t    OBJMAN_VT_SIM_TICK_MARK   = 0x220; // uint32_t (this, bool is_begin, double sim_time)
    constexpr size_t    OBJMAN_VT_DT1_LOG         = 0x228; // void (this, const char* msg)
    constexpr size_t    OBJMAN_OFF_DT1_ENABLED    = 0x25DC;

    // basic_game.codelib & basic_input.codelib (smooth native FPS camera, UI/tooltips & input decoupled from lockstep dt)
    constexpr uintptr_t BASIC_GAME_HIDER_TICK        = 0x01E250; // stolen = 16 bytes (i_hider::tick(hider, float dt) - UI panels/menus/tooltips)
    constexpr uintptr_t BASIC_RENDER_FADER_TICK   = 0x3A0D0; // i_fader "tick"(this, ev): ev+0x10 = frame dt, +0x170 = time left
    constexpr uintptr_t BASIC_GAME_CAMERA_TICK       = 0x032990; // stolen = 14 bytes (i_camera::tick(cam, float dt))
    constexpr uintptr_t BASIC_GAME_CURSOR_TICK_IMPL  = 0x1102D0; // i_cursor::tick(cursor, float dt) - tooltip hover accumulator [+0x1D0]
    constexpr uintptr_t BASIC_GAME_CURSOR_TICK_THUNK = 0x113100; // 10-byte thunk + 6B int3 pad -> 14B direct jump
    constexpr uintptr_t BASIC_INPUT_TICK             = 0x005F30; // stolen = 16 bytes (i_input::tick(inp, float dt))

    // basic_sound.codelib (keep XAudio2 active & fed real frame dt during Deployment, Pause & wait frames)
    constexpr uintptr_t BASIC_SOUND_ON_ACTIVATE      = 0x015030; // stolen = 16 bytes (i_audioman::on_activate(this, bool active))
    constexpr uintptr_t BASIC_SOUND_TICK             = 0x0150C0; // stolen = 14 bytes (i_audioman::tick(this, float dt))

    // adv_physic.codelib
    constexpr uintptr_t PHYSIC_HUMAN_VOICE_TICK   = 0x0C3440; // stolen = 16 bytes (cosmetic soldier voice barks)
    constexpr uintptr_t PHYSIC_SET_ORDERED        = 0x12C3B0; // unit vt[0x5A0](on): +0x782 "ordered by the player"
    constexpr uintptr_t PHYSIC_SET_ORDERED_VTABLES[] = {0x1D3A08, 0x1D6748, 0x1D6D10, 0x1D72D8, 0x1D7BE0}; // every class using it
    constexpr size_t    PHYSIC_HUMAN_OFF_LCG      = 0x4C60;   // soldier main simulation LCG state0
    constexpr uintptr_t PHYSIC_HUMAN_SWAY_TICK    = 0x0BFD80; // stolen = 15 bytes; close-up pose sway, 50 m camera check (hum, dt)
    constexpr uintptr_t PHYSIC_VEHICLE_WHEEL_FX   = 0x165540; // stolen = 15 bytes; per-wheel dust/dirt/track effects (vehicle, dt)
    constexpr uintptr_t PHYSIC_WHEEL_DUST         = 0x16FAD0; // stolen = 21 bytes; one wheel, feeds the vehicle's sight-blocking dust
    constexpr size_t    WHEEL_OFF_POS = 0x30, WHEEL_OFF_VEHICLE = 0x138;
    constexpr size_t    PHYSIC_VEHICLE_OFF_LCG    = 0xBD4;    // vehicle main simulation LCG state0

    // adv_game.codelib
    constexpr uintptr_t GAME_SQUAD_VOICE_TICK     = 0x06FF20; // stolen = 15 bytes (cosmetic squad voice banter)
    constexpr size_t    GAME_DIVISIONS_OFF_LCG    = 0x0308;   // i_divisions main simulation LCG state0
    constexpr uintptr_t GAME_PILEFF_TICK          = 0x0FE630; // stolen = 16 bytes (i_pileff::tick - per-frame track link clear)
    constexpr uintptr_t GAME_ANIMCH_UPDATE        = 0x10FDE0; // stolen = 16 bytes (zero camera LOD pose period)
    constexpr uintptr_t GAME_AIMAP_THREAD_PROC    = 0x11A3F0; // _beginthreadex -> 0 forces sync main-thread fallback
    constexpr uintptr_t GAME_PATH_THREAD_ENTRY    = 0x16F850; // captures PathManager* + thread ID for lockstep barrier
    constexpr uintptr_t GAME_PATH_SLEEP_RET_MID1  = 0x16C34C; // return addr of mid-pass Sleep() (long branch)
    constexpr uintptr_t GAME_PATH_SLEEP_RET_MID2  = 0x16C382; // return addr of mid-pass Sleep() (short branch)
    constexpr uintptr_t GAME_PATH_SLEEP_RET_PASS  = 0x16C567; // return addr of end-of-pass Sleep() in Path thread

    // adv_interf.codelib
    constexpr uintptr_t INTERF_ISSUE_BG_ORDER     = 0x14220; // stolen = 16 bytes
    constexpr uintptr_t INTERF_ISSUE_ORDER        = 0x14660; // stolen = 17 bytes
    constexpr uintptr_t INTERF_SERIALIZE_ORDER    = 0x147A0; // void (intereff, play_snd, ord, units, mods, f1, f2)
    constexpr uintptr_t INTERF_ORDER_PATHS        = 0x20400; // stolen = 15; void (intereff): rebuilds the drawn order paths
    constexpr size_t    INTERF_OFF_PATHS_ID       = 0x364;   // int[2] drawing ids, -1 until the battle interface exists
    constexpr size_t    INTERF_OFF_PATHS_FLIP     = 0x398;   // bit 0 selects the id in use
    constexpr uintptr_t INTERF_REPLAY_EVENT       = 0x14A80; // void (intereff, const void* data, uint32_t size)
    constexpr uintptr_t INTERF_SERIALIZE_PHASE    = 0x155A0; // void (intereff, uint8_t is_end_placement)
    constexpr uintptr_t INTERF_DO_END_PLACEMENT   = 0x15A10; // stolen = 16 bytes
    constexpr uintptr_t INTERF_DO_START_BATTLE    = 0x15AA0; // stolen = 16 bytes
    constexpr uintptr_t INTERF_UPDATE_AUDIO_FADE  = 0x290F0; // void (intereff) -> syncs i_audioman->set_fade_rate(+1/-1)
    constexpr uintptr_t INTERF_UI_TIMER_TICK      = 0x44840; // stolen = 16 bytes (pause menu & binocular/HUD dt update)
    constexpr uintptr_t INTERF_FRAME_UPDATE       = 0x54C20; // stolen = 18 bytes (guaranteed Frame-1 capture)
    constexpr uintptr_t INTERF_MAPEFF_TICK        = 0x5F8B0; // stolen = 15 bytes (i_mapeff::tick(map, float dt))

    constexpr size_t    INTERF_OFF_CAMERA         = 0x1F8; // i_camera*  (vt[0x28]=eye_pos, vt[0x90]=view_proj 4x4)
    constexpr size_t    INTERF_OFF_MAPEFF         = 0x258; // i_mapeff*  (vt[0x20]=is_2d_map_open)
    constexpr size_t    INTERF_OFF_SELECT         = 0x270; // i_select*  (vt[0xF8]=selected uint32_t handles array)
    constexpr size_t    INTERF_OFF_CTRLTIMER      = 0x288; // i_ctrltimer*
    constexpr size_t    INTERF_OFF_DIVISIONS      = 0x290; // i_divisions* (vt[0x58](handle) -> div_unit*)
    constexpr size_t    INTERF_OFF_LANDBASE       = 0x2A0; // i_landbase*  (vt[0xB0](vec3*) -> ground height y)
    constexpr size_t    INTERF_OFF_TACTICS        = 0x2F8; // i_formation* / i_tactics*
    constexpr size_t    INTERF_OFF_REPLAYING_FLAG = 0x107A;
    constexpr size_t    TACTICS_VT_ISSUE_ORDER    = 0x80;
}

struct DiegeticUnitMarker {
    uint32_t handle = 0;
    uint32_t platoon = 0;
    float    x = 0.0f, y = 0.0f, z = 0.0f;
    bool     peer_selected = false;
    bool     peer_ordered = false;
    uint8_t  order_sender_role = 0;
    float    order_age_sec = 0.0f;
    uint8_t  claim_owner = 0; // 0=none, 1=Host, 2=Client
};

struct DiegeticScene {
    bool     valid = false;
    bool     local_map_open = false;
    float    view_proj[16] = {};
    float    local_eye[3] = {};
    float    local_look[3] = {};
    bool     has_peer_cam = false;
    bool     peer_map_open = false;
    uint8_t  peer_role = 1;
    float    peer_cam[3] = {};
    std::vector<DiegeticUnitMarker> unit_markers;
    std::vector<coop::ActivePing>   pings;
};

bool install_all_hooks(bool& out_is_tacgame);
void ensure_late_module_hooks();
void remove_all_hooks();
void poll_background_actions();
void set_game_hwnd(void* hwnd);
void* get_real_foreground_window();
bool is_split_window_mode();
bool get_diegetic_scene(DiegeticScene& out);
bool is_battle_phase_started();
bool in_lockstep_tick(); // calling thread is executing a committed turn
bool has_pending_host_battle_launch();
bool launch_pending_host_battle(bool force_bypass);

} // namespace gtmf::engine
