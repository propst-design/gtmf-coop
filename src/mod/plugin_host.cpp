#include "plugin_host.h"
#include "engine_hooks.h"
#include "lockstep.h"
#include "../common/log.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>
#include <cstring>
#include <atomic>

namespace gtmf::plugin_host {

namespace {

std::mutex                        g_mtx;
std::vector<GtmfPluginCallbacksV1> g_plugins;
std::atomic<uintptr_t>            g_cached_adv_game{0};
std::atomic<uint32_t>             g_plugin_count{0};
std::atomic<bool>                 g_enabled{false};
std::atomic<uint32_t>             g_battle_tab_plugin_count{0};

bool api_register_plugin(const GtmfPluginCallbacksV1* cb) {
    if (!cb || cb->abi_version != GTMF_PLUGIN_ABI_V1) return false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        // Prevent duplicate registration of the same event_magic/name
        for (const auto& existing : g_plugins) {
            if (cb->event_magic != 0 && existing.event_magic == cb->event_magic) return true;
        }
        g_plugins.push_back(*cb);
        g_plugin_count.store(static_cast<uint32_t>(g_plugins.size()));
        if (cb->on_render_battle_tab) {
            g_battle_tab_plugin_count.fetch_add(1);
        }
    }
    LOG_INFO("Plugin attached to gtmf-coop host ABI v1: '%s' (magic=0x%08X)",
             cb->name ? cb->name : "(unnamed)", cb->event_magic);
    uintptr_t ag = g_cached_adv_game.load();
    if (ag && cb->on_battle_init) {
        cb->on_battle_init(ag);
    }
    return true;
}

bool api_is_lockstep_active() {
    return coop::LockstepManager::instance().is_lockstep_active();
}

bool api_is_tacgame() {
    return coop::LockstepManager::instance().is_tacgame();
}

bool api_is_battle_phase_started() {
    return engine::is_battle_phase_started();
}

void api_emit_lockstep_event(const uint8_t* data, uint32_t len) {
    if (!data || len == 0) return;
    coop::LockstepManager::instance().on_local_order_captured(data, len);
}

void* api_get_real_foreground_window() {
    return engine::get_real_foreground_window();
}

const GtmfCoopHostApiV1 g_host_api = {
    GTMF_PLUGIN_ABI_V1,
    &api_register_plugin,
    &api_is_lockstep_active,
    &api_is_tacgame,
    &api_is_battle_phase_started,
    &api_emit_lockstep_event,
    &api_get_real_foreground_window,
};

} // namespace

void enable() { g_enabled.store(true); }

void notify_battle_init(uintptr_t adv_game_base) {
    g_cached_adv_game.store(adv_game_base);
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    for (const auto& p : snap) {
        if (p.on_battle_init) p.on_battle_init(adv_game_base);
    }
}

void notify_frame_update(void* intereff, bool battle_started, bool coop_active, bool menu_open, bool window_focused) {
    if (g_plugin_count.load() == 0) return;
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    for (const auto& p : snap) {
        if (p.on_frame_update) p.on_frame_update(intereff, battle_started, coop_active, menu_open, window_focused);
    }
}

void notify_sim_tick(void* intereff, uint32_t phys_ms, bool coop_active) {
    if (g_plugin_count.load() == 0) return;
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    for (const auto& p : snap) {
        if (p.on_sim_tick) p.on_sim_tick(intereff, phys_ms, coop_active);
    }
}

bool dispatch_committed_event(void* intereff, const uint8_t* data, uint32_t len) {
    if (!data || len < 4 || g_plugin_count.load() == 0) return false;
    uint32_t magic = 0;
    memcpy(&magic, data, 4);
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    for (const auto& p : snap) {
        if (p.event_magic != 0 && p.event_magic == magic) {
            if (p.on_committed_event) p.on_committed_event(intereff, data, len);
            return true;
        }
    }
    return false;
}

std::string plugin_names() {
    std::vector<std::string> names;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        for (const auto& p : g_plugins) names.push_back(p.name ? p.name : "(unnamed)");
    }
    std::sort(names.begin(), names.end());
    std::string s;
    for (const auto& n : names) s += (s.empty() ? "" : ", ") + n;
    return s.empty() ? "none" : s;
}

bool has_plugins() {
    return g_plugin_count.load() > 0;
}

bool has_battle_tab_plugins() {
    return g_battle_tab_plugin_count.load() > 0;
}

void render_world_overlays(const GtmfOverlayDrawV1* draw, bool is_tacgame) {
    if (!draw || g_plugin_count.load() == 0) return;
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    for (const auto& p : snap) {
        if (p.on_render_world_overlay) p.on_render_world_overlay(draw, is_tacgame);
    }
}

float render_battle_tab_slots(const GtmfOverlayDrawV1* draw, float x, float y, float w, float alpha,
                              bool is_tacgame, bool battle_started) {
    if (!draw || g_plugin_count.load() == 0) return 0.0f;
    std::vector<GtmfPluginCallbacksV1> snap;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        snap = g_plugins;
    }
    float total_h = 0.0f;
    for (const auto& p : snap) {
        if (p.on_render_battle_tab) {
            float h = p.on_render_battle_tab(draw, x, y + total_h, w, alpha, is_tacgame, battle_started);
            if (h > 0.0f) total_h += h;
        }
    }
    return total_h;
}

} // namespace gtmf::plugin_host

extern "C" const GtmfCoopHostApiV1* __cdecl gtmf_coop_get_plugin_api() {
    return gtmf::plugin_host::g_enabled.load() ? &gtmf::plugin_host::g_host_api : nullptr;
}
