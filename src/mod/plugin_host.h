#pragma once
#include "../common/plugin_api.h"
#include <cstdint>
#include <string>

namespace gtmf::plugin_host {

// Until this is called the plugin API is not offered, so plugins fall back to standalone mode.
void enable();
void notify_battle_init(uintptr_t adv_game_base);
void notify_frame_update(void* intereff, bool battle_started, bool coop_active, bool menu_open, bool window_focused);
void notify_sim_tick(void* intereff, uint32_t phys_ms, bool coop_active);
bool dispatch_committed_event(void* intereff, const uint8_t* data, uint32_t len);

bool has_plugins();
std::string plugin_names(); // sorted, comma-separated
bool has_battle_tab_plugins();
void render_world_overlays(const GtmfOverlayDrawV1* draw, bool is_tacgame);
float render_battle_tab_slots(const GtmfOverlayDrawV1* draw, float x, float y, float w, float alpha,
                              bool is_tacgame, bool battle_started);

} // namespace gtmf::plugin_host

extern "C" const GtmfCoopHostApiV1* __cdecl gtmf_coop_get_plugin_api();
