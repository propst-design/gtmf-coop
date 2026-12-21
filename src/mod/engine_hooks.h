#pragma once
#include <cstdint>

namespace gtmf::engine {

// Verified RVAs for GRAVITECH3 ver. 6.00 (Build Sep 20 2024 16:43:17 final release, x64)
namespace rva {
    // base_shell.codelib
    constexpr uintptr_t SHELL_SET_BATTLE_SEED     = 0x19A50; // stolen = 15 bytes

    // base_main.codelib
    constexpr uintptr_t MAIN_GET_TRACK_STATE      = 0x08470; // TrackState* ()
    constexpr uintptr_t MAIN_CTRLTIMER_TICK       = 0x093B0; // stolen = 14 bytes
    constexpr uintptr_t MAIN_CTRLTIMER_VTABLE     = 0x3BA48;
    constexpr size_t    CTRLTIMER_VT_SET_SPEED    = 0x18;
    constexpr size_t    CTRLTIMER_VT_SET_PAUSED   = 0x28;
    constexpr size_t    CTRLTIMER_VT_GET_MODE     = 0x40;
    constexpr size_t    CTRLTIMER_VT_RECORD_EVENT = 0x48;

    // i_objman vtable
    constexpr size_t    OBJMAN_VT_SIM_TICK_MARK   = 0x220; // uint32_t (this, bool is_begin, double sim_time)
    constexpr size_t    OBJMAN_OFF_DT1_ENABLED    = 0x25DC;

    // adv_interf.codelib
    constexpr uintptr_t INTERF_ISSUE_BG_ORDER     = 0x13FA0; // stolen = 16 bytes
    constexpr uintptr_t INTERF_ISSUE_ORDER        = 0x143E0; // stolen = 17 bytes
    constexpr uintptr_t INTERF_SERIALIZE_ORDER    = 0x14520; // void (intereff, play_snd, ord, units, mods, f1, f2)
    constexpr uintptr_t INTERF_REPLAY_EVENT       = 0x14800; // void (intereff, const void* data, uint32_t size)
    constexpr uintptr_t INTERF_SERIALIZE_PHASE    = 0x15090; // void (intereff, uint8_t is_end_placement)
    constexpr uintptr_t INTERF_DO_END_PLACEMENT   = 0x154F0; // stolen = 16 bytes
    constexpr uintptr_t INTERF_DO_START_BATTLE    = 0x15580; // stolen = 16 bytes
    constexpr uintptr_t INTERF_FRAME_UPDATE       = 0x545B0; // stolen = 18 bytes (guaranteed Frame-1 capture)

    constexpr size_t    INTERF_OFF_CTRLTIMER      = 0x288;
    constexpr size_t    INTERF_OFF_TACTICS        = 0x2F8;
    constexpr size_t    INTERF_OFF_REPLAYING_FLAG = 0x107A;
    constexpr size_t    TACTICS_VT_ISSUE_ORDER    = 0x80;
}

bool install_all_hooks(bool& out_is_tacgame);
void remove_all_hooks();
void poll_background_actions();
void set_game_hwnd(void* hwnd);

} // namespace gtmf::engine
