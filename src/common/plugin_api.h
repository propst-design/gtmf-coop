#pragma once
#include <cstdint>

// Stable C ABI v1 allowing standalone GTMF mods (such as gtmf-trench-dig)
// to attach to gtmf-coop (dinput8.dll) at runtime for deterministic lockstep
// event sync, shared Steam-Overlay-safe D3D11 rendering, and F6 menu slots
// with zero duplicate inline hooks and zero filename collisions.

constexpr uint32_t GTMF_PLUGIN_ABI_V1 = 1;

struct GtmfOverlayDrawV1 {
    void (*push_rect)(float x, float y, float w, float h, float r, float g, float b, float a);
    void (*push_border)(float x, float y, float w, float h, float thick, float r, float g, float b, float a);
    void (*push_line)(float x0, float y0, float x1, float y1, float thick, float r, float g, float b, float a);
    void (*push_tri)(float x0, float y0, float x1, float y1, float x2, float y2, float r, float g, float b, float a);
    void (*push_ring)(float cx, float cy, float rad, float thick, int segs, float r, float g, float b, float a);
    void (*push_text)(float x, float y, float scale, const char* text, float r, float g, float b, float a);
    void (*push_text_centered)(float x, float y, float w, float h, float scale, const char* text, float r, float g, float b, float a);
    void (*push_pill_tag)(float cx, float cy, float scale, const char* text, float ar, float ag, float ab, float a);
    bool (*project_world)(float wx, float wy, float wz, float* out_sx, float* out_sy);
    bool (*ui_button)(float x, float y, float w, float h, const char* label, float scale,
                      float ar, float ag, float ab, bool active, bool disabled, float alpha);
    void (*show_toast)(const char* msg);
    void (*close_menu)();
    float screen_w;
    float screen_h;
};

struct GtmfPluginCallbacksV1 {
    uint32_t    abi_version;   // Must be GTMF_PLUGIN_ABI_V1
    uint32_t    event_magic;   // 4-byte magic prefix for custom lockstep events (0 if unused)
    const char* name;          // Short display name (e.g. "Trench Digging")

    // Called once per tactical battle when adv_game.codelib is bound (or immediately on register if already bound)
    void (*on_battle_init)(uintptr_t adv_game_base);

    // Called every tactical frame inside i_intereff frame update (main UI/sim thread)
    void (*on_frame_update)(void* intereff, bool battle_started, bool coop_active, bool menu_open, bool window_focused);

    // Called on the main sim thread inside the official DT1 sim tick window (exact phys_ms delta)
    void (*on_sim_tick)(void* intereff, uint32_t phys_ms, bool coop_active);

    // Called on the main sim thread when a committed lockstep event matches event_magic
    void (*on_committed_event)(void* intereff, const uint8_t* data, uint32_t len);

    // Called inside D3D11 PrePresent pass to draw 3D diegetic markers / toasts
    void (*on_render_world_overlay)(const GtmfOverlayDrawV1* draw, bool is_tacgame);

    // Optional F6 -> BATTLE tab panel slot. Returns vertical height consumed (e.g. 74.0f), or 0.0f.
    float (*on_render_battle_tab)(const GtmfOverlayDrawV1* draw, float x, float y, float w, float alpha,
                                  bool is_tacgame, bool battle_started);
};

struct GtmfCoopHostApiV1 {
    uint32_t abi_version; // GTMF_PLUGIN_ABI_V1

    bool (*register_plugin)(const GtmfPluginCallbacksV1* cb);
    bool (*is_lockstep_active)();
    bool (*is_tacgame)();
    bool (*is_battle_phase_started)();
    void (*emit_lockstep_event)(const uint8_t* data, uint32_t len);
    void* (*get_real_foreground_window)();
};

using GtmfCoopGetPluginApiFn = const GtmfCoopHostApiV1* (__cdecl*)();
