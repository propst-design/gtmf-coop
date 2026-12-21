#pragma once
#include "../common/protocol.h"
#include "ipc_client.h"
#include <cstdint>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <string>

namespace gtmf::coop {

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
    uint32_t rtt_ms = 0;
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

    bool is_lockstep_active() const { return m_lockstep_active.load(); }
    bool is_host() const { return m_is_host.load(); }
    bool has_synced_seed(uint32_t& out_seed) const;

    // Called from adv_interf order capture hook
    void on_local_order_captured(const uint8_t* data, size_t len);
    // Called from adv_interf placement end / start battle hook
    void on_local_phase_captured(const uint8_t* data, size_t len, bool is_end_placement);
    // Called from hotkey/HUD for pause/speed/ready requests
    void request_pause_toggle();
    void request_speed_set(uint16_t speed_x100);
    void request_deploy_ready();

    // Called from base_main i_ctrltimer::tick hook
    // Returns true if a committed turn is ready to step; false means stall simulation (render only).
    bool pop_next_turn(CommittedTurn& out_turn);
    // Called after a tick completes with the DT1 PRNG hash returned by i_objman->vtable[0x220](false)
    void on_turn_executed(uint32_t turn_id, uint32_t dt1_hash, uint32_t sim_time_ms);
    void on_sp_diag_tick(uint32_t dt1_hash);
    void on_battle_seed_observed(uint32_t seed);
    void on_battle_loaded();
    bool consume_pending_start_battle_trigger();

    // Called from opgame CreateProcessA hook when Host launches tacgame
    void on_host_launching_tacgame(const std::string& tac_image_path, uint32_t seed);

    // Returns pending tacgame auto-launch request for Client in opgame (if any)
    bool consume_pending_client_tac_launch();

    HudSnapshot get_hud_snapshot() const;

private:
    void on_ipc_message(proto::MsgType type, const uint8_t* data, size_t len);

    ipc::IpcClient m_ipc;
    int m_slot = 0;
    bool m_is_tacgame = false;

    std::atomic<bool> m_lockstep_active{false};
    std::atomic<bool> m_is_host{true};
    std::atomic<bool> m_has_synced_seed{false};
    std::atomic<uint32_t> m_synced_seed{0};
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
};

} // namespace gtmf::coop
