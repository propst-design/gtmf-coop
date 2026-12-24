#pragma once
#include "../common/protocol.h"
#include "ipc_client.h"
#include <cstdint>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <string>
#include <map>

namespace gtmf::coop {

struct ActivePing {
    uint8_t  sender_role = 0; // 0 = Host, 1 = Client
    uint8_t  kind = 0;        // 0 = MOVE, 1 = ENEMY, 2 = DEFEND
    float    x = 0, y = 0, z = 0;
    uint64_t created_ms = 0;
};

struct PeerPresenceState {
    bool     valid = false;
    uint8_t  sender_role = 1;
    bool     map_open = false;
    float    cam_x = 0, cam_y = 0, cam_z = 0;
    float    eye_x = 0, eye_y = 0, eye_z = 0;
    uint64_t updated_ms = 0;
    std::vector<uint32_t> selected_handles;
};

struct OrderFlashItem {
    uint8_t  sender_role = 0;
    uint64_t created_ms = 0;
    std::vector<uint32_t> handles;
};

struct PlatoonClaimInfo {
    uint32_t platoon_handle = 0;
    uint32_t rep_unit_handle = 0;
    uint8_t  owner = 0; // 1 = Host, 2 = Client
};

struct DiegeticStateSnapshot {
    PeerPresenceState                    peer_presence;
    std::vector<ActivePing>              pings;
    std::map<uint32_t, PlatoonClaimInfo> platoon_claims; // platoon_handle -> info
    std::vector<OrderFlashItem>          order_flashes;
};

struct CommittedTurn {
    uint32_t turn_id = 0;
    uint32_t phys_ms = proto::DEFAULT_STEP_MS;
    float    visual_dt = 0.05f;
    uint32_t tick_flags = 3;
    bool     paused = false;
    uint16_t speed_x100 = 100;
    std::vector<std::vector<uint8_t>> events;
};

struct HudSnapshot {
    bool     bridge_connected = false;
    bool     peer_connected = false;
    bool     peer_in_tac = false;
    bool     lockstep_active = false;
    bool     is_host = true;
    bool     stalled = false;
    bool     paused = false;
    bool     local_deploy_ready = false;
    bool     peer_deploy_ready = false;
    bool     battle_started = false;
    bool     desync_detected = false;
    bool     version_mismatch = false;
    bool     mods_mismatch = false;
    bool     sim_opts_mismatch = false;
    bool     peer_dropped_mid_battle = false;
    uint32_t rtt_ms = 0;
    uint32_t effective_delay = proto::DEFAULT_INPUT_DELAY_TURNS;
    uint32_t current_turn = 0;
    uint32_t battle_seed = 0;
    uint32_t last_dt1_hash = 0;
    uint32_t desync_turn = 0;
    uint32_t desync_host_hash = 0;
    uint32_t desync_client_hash = 0;
    uint32_t orders_sent = 0;
    uint32_t orders_executed = 0;
    uint16_t speed_x100 = 100;
    std::string peer_name;
    std::string status_line;
};

class LockstepManager {
public:
    static LockstepManager& instance();

    void init(int slot, bool is_tacgame);
    void shutdown();
    void release_bridge(); // the battle hands the bridge pipe back to the menu process

    bool is_lockstep_active() const { return m_lockstep_active.load(); }
    bool has_lockstep_ever_activated() const { return m_lockstep_ever_activated.load(); }
    bool is_host() const { return m_is_host.load(); }
    bool is_role_known() const { return m_role_received.load(); }
    int  slot() const { return m_slot; }
    bool is_tacgame() const { return m_is_tacgame; }
    bool has_synced_seed(uint32_t& out_seed) const;
    bool has_synced_sim_opts(proto::SimOptsPayload& out_opts) const;

    // Pre-Battle Settings Comparison, Bidirectional Sync & Agreement (Protocol v5)
    bool get_prebattle_state(proto::PreBattleStatePayload& out) const;
    bool is_prebattle_cleared() const;
    void send_prebattle_action(proto::PreBattleActionKind action);
    bool consume_pending_prebattle_review();

    // Called from adv_interf order capture hook
    void on_local_order_captured(const uint8_t* data, size_t len);
    // Called from adv_interf placement end / start battle hook
    void on_local_phase_captured(const uint8_t* data, size_t len, bool is_end_placement);
    // Called from hotkey/HUD for pause/speed/ready/disconnect requests
    void request_pause_toggle();
    void request_speed_set(uint16_t speed_x100);
    void request_deploy_ready();
    void reject_battle_start(); // host: deployments differ, return both players to deployment
    void request_bridge_shutdown();

    // Called from base_main i_ctrltimer::tick hook
    // Returns true if a committed turn is ready to step; false means stall simulation (render only).
    bool pop_next_turn(CommittedTurn& out_turn);
    // Called after a tick completes with the DT1 PRNG hash returned by i_objman->vtable[0x220](false)
    void on_turn_executed(uint32_t turn_id, uint32_t dt1_hash, uint32_t sim_time_ms);
    void on_sp_diag_tick(uint32_t dt1_hash);
    // Relays a desync-diagnostics message to the partner's mod
    void send_diag(proto::MsgType type, const void* data, size_t len) { m_ipc.send(type, data, len); }
    void on_battle_seed_observed(uint32_t seed);
    void on_battle_loaded();
    bool consume_pending_start_battle_trigger();

    // Called from opgame CreateProcessA hook when Host launches tacgame
    void on_host_launching_tacgame(const std::string& tac_image_path, uint32_t seed);

    // Returns pending tacgame auto-launch request for Client in opgame (if any)
    bool consume_pending_client_tac_launch();

    // Out-of-band diegetic co-op markers (never touch lockstep or DT1 RNG!)
    void send_local_presence(const proto::PeerPresencePayload& p);
    void emit_tactical_ping(uint8_t kind, float wx, float wy, float wz);
    void toggle_platoon_claim(uint32_t platoon_handle, uint32_t rep_unit_handle);
    void emit_local_order_flash(const std::vector<uint32_t>& handles);
    DiegeticStateSnapshot get_diegetic_snapshot() const;

    HudSnapshot get_hud_snapshot() const;

private:
    void on_ipc_message(proto::MsgType type, const uint8_t* data, size_t len);

    ipc::IpcClient m_ipc;
    int m_slot = 0;
    bool m_is_tacgame = false;

    std::atomic<bool> m_lockstep_active{false};
    std::atomic<bool> m_lockstep_ever_activated{false};
    std::atomic<bool> m_is_host{true};
    std::atomic<bool> m_role_received{false};
    std::atomic<bool> m_has_synced_seed{false};
    std::atomic<uint32_t> m_synced_seed{0};
    bool m_has_synced_sim_opts = false;
    proto::SimOptsPayload m_synced_sim_opts{};
    bool m_has_prebattle = false;
    proto::PreBattleStatePayload m_prebattle{};
    std::atomic<bool> m_pending_pb_review{false};
    bool m_prev_pb_review_flag = false;
    std::atomic<bool> m_pending_client_launch{false};
    std::atomic<bool> m_battle_loaded_sent{false};
    std::atomic<bool> m_pending_start_battle{false};
    uint64_t m_last_turn_tick_ms = 0;

    mutable std::mutex m_mtx;
    std::deque<CommittedTurn> m_committed_turns;
    HudSnapshot m_hud;
    std::vector<uint8_t> m_tac_recv_buf;
    uint32_t m_tac_expected_size = 0;
    uint32_t m_tac_expected_crc = 0;
    uint32_t m_diag_frames = 0;

    // Out-of-band diegetic marker state (guarded by m_mtx)
    PeerPresenceState                    m_peer_presence;
    std::vector<ActivePing>              m_pings;
    std::map<uint32_t, PlatoonClaimInfo> m_platoon_claims;
    std::vector<OrderFlashItem>          m_order_flashes;
};

} // namespace gtmf::coop
