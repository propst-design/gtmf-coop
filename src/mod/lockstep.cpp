#include "lockstep.h"
#include "../common/log.h"
#include <windows.h>
#include <cstring>
#include <fstream>

namespace gtmf::coop {

LockstepManager& LockstepManager::instance() {
    static LockstepManager s;
    return s;
}

void LockstepManager::init(int slot, bool is_tacgame) {
    m_slot = slot;
    m_is_tacgame = is_tacgame;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.status_line = is_tacgame ? "Tactical: waiting for bridge" : "Menu/Op: waiting for bridge";
    }
    m_ipc.start(slot, is_tacgame, [this](proto::MsgType t, const uint8_t* d, size_t n) {
        on_ipc_message(t, d, n);
    });
}

void LockstepManager::shutdown() {
    m_ipc.stop();
}

bool LockstepManager::has_synced_seed(uint32_t& out_seed) const {
    if (!m_has_synced_seed.load()) return false;
    out_seed = m_synced_seed.load();
    return true;
}

void LockstepManager::on_local_order_captured(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.orders_sent++;
    }
    LOG_INFO("Captured local DT3 order (%zu bytes), sending to bridge", len);
    m_ipc.send(proto::MsgType::LocalOrderCaptured, data, len);
}

void LockstepManager::on_local_phase_captured(const uint8_t* data, size_t len, bool is_end_placement) {
    if (!data || len == 0) return;
    LOG_INFO("Captured local DT3d phase blob (end_placement=%d, %zu bytes), sending to bridge",
             is_end_placement ? 1 : 0, len);
    m_ipc.send(proto::MsgType::PlacementBlob, data, len);
}

void LockstepManager::request_pause_toggle() {
    proto::LocalControlPayload ctrl{};
    ctrl.kind = 1;
    m_ipc.send(proto::MsgType::LocalControlReq, &ctrl, sizeof(ctrl));
}

void LockstepManager::request_speed_set(uint16_t speed_x100) {
    proto::LocalControlPayload ctrl{};
    ctrl.kind = 2;
    ctrl.speed_x100 = speed_x100;
    m_ipc.send(proto::MsgType::LocalControlReq, &ctrl, sizeof(ctrl));
}

void LockstepManager::request_deploy_ready() {
    proto::LocalControlPayload ctrl{};
    ctrl.kind = 3;
    m_ipc.send(proto::MsgType::LocalControlReq, &ctrl, sizeof(ctrl));
}

bool LockstepManager::pop_next_turn(CommittedTurn& out_turn) {
    std::lock_guard<std::mutex> lk(m_mtx);
    uint64_t now = GetTickCount64();
    if (m_committed_turns.empty()) {
        // Only display [SYNCING] if genuinely stalled >200ms (not between normal 50ms steps at 150 FPS)
        m_hud.stalled = m_lockstep_active.load() && (m_last_turn_tick_ms != 0) && ((now - m_last_turn_tick_ms) > 200);
        return false;
    }
    out_turn = std::move(m_committed_turns.front());
    m_committed_turns.pop_front();
    m_last_turn_tick_ms = now;
    m_hud.stalled = false;
    m_hud.current_turn = out_turn.turn_id;
    m_hud.paused = out_turn.paused;
    m_hud.speed_x100 = out_turn.speed_x100;
    m_hud.orders_executed += static_cast<uint32_t>(out_turn.events.size());
    return true;
}

void LockstepManager::on_turn_executed(uint32_t turn_id, uint32_t dt1_hash, uint32_t sim_time_ms) {
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.last_dt1_hash = dt1_hash;
    }
    proto::TurnDonePayload done{};
    done.turn_id = turn_id;
    done.dt1_hash = dt1_hash;
    done.sim_time_ms = sim_time_ms;
    m_ipc.send(proto::MsgType::TurnDone, &done, sizeof(done));
}

void LockstepManager::on_sp_diag_tick(uint32_t dt1_hash) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_hud.last_dt1_hash = dt1_hash;
    m_diag_frames++;
    if (m_diag_frames == 1 || (m_diag_frames % 120) == 0) {
        LOG_INFO("DT1 diag tick #%u: hash=0x%08X", m_diag_frames, dt1_hash);
    }
}

void LockstepManager::on_battle_seed_observed(uint32_t seed) {
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.battle_seed = seed;
    }
    if (m_is_host.load() && m_ipc.is_connected()) {
        m_ipc.send(proto::MsgType::BattleSeedSync, &seed, sizeof(seed));
    }
}

void LockstepManager::on_battle_loaded() {
    if (!m_battle_loaded_sent.exchange(true)) {
        LOG_INFO("Map & i_intereff loaded -> sending BattleLoaded ready signal to bridge");
        m_ipc.send(proto::MsgType::BattleLoaded, nullptr, 0);
    }
}

bool LockstepManager::consume_pending_start_battle_trigger() {
    return m_pending_start_battle.exchange(false);
}

void LockstepManager::on_host_launching_tacgame(const std::string& tac_image_path, uint32_t seed) {
    if (!m_is_host.load() || !m_ipc.is_connected()) return;
    std::ifstream f(tac_image_path, std::ios::binary | std::ios::ate);
    if (!f) {
        LOG_WARN("Host could not open %s for sync", tac_image_path.c_str());
        return;
    }
    auto sz = static_cast<size_t>(f.tellg());
    f.seekg(0);
    std::vector<uint8_t> buf(sz);
    f.read(reinterpret_cast<char*>(buf.data()), sz);

    proto::TacImageBeginPayload beg{};
    beg.total_size = static_cast<uint32_t>(sz);
    beg.crc32 = proto::crc32_compute(buf.data(), buf.size());
    beg.battle_seed = seed;
    LOG_INFO("Host syncing tacgame_image.cfgpack (%zu bytes, crc=0x%08X) to peer", sz, beg.crc32);
    m_ipc.send(proto::MsgType::TacImageBegin, &beg, sizeof(beg));

    constexpr size_t CHUNK = 32768;
    for (size_t off = 0; off < sz; off += CHUNK) {
        size_t n = (sz - off < CHUNK) ? (sz - off) : CHUNK;
        std::vector<uint8_t> pkt(4 + n);
        uint32_t off32 = static_cast<uint32_t>(off);
        memcpy(pkt.data(), &off32, 4);
        memcpy(pkt.data() + 4, buf.data() + off, n);
        m_ipc.send(proto::MsgType::TacImageChunk, pkt.data(), pkt.size());
    }
    m_ipc.send(proto::MsgType::TacImageEnd, nullptr, 0);
}

bool LockstepManager::consume_pending_client_tac_launch() {
    return m_pending_client_launch.exchange(false);
}

HudSnapshot LockstepManager::get_hud_snapshot() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    HudSnapshot snap = m_hud;
    snap.bridge_connected = m_ipc.is_connected();
    snap.lockstep_active = m_lockstep_active.load();
    snap.is_host = m_is_host.load();
    return snap;
}

void LockstepManager::on_ipc_message(proto::MsgType type, const uint8_t* data, size_t len) {
    switch (type) {
    case proto::MsgType::PeerStatus: {
        if (len < sizeof(proto::PeerStatusPayload)) break;
        const auto* st = reinterpret_cast<const proto::PeerStatusPayload*>(data);
        m_is_host.store(st->role == 0);
        bool active = (st->peer_connected != 0) && (st->peer_in_tac != 0) && m_is_tacgame;
        bool prev = m_lockstep_active.exchange(active);
        if (active != prev) {
            LOG_INFO("Lockstep active changed: %d -> %d (role=%s, peer=%s)",
                     prev ? 1 : 0, active ? 1 : 0,
                     st->role == 0 ? "HOST" : "CLIENT", st->peer_name);
        }
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.peer_connected = st->peer_connected != 0;
        m_hud.peer_in_tac = st->peer_in_tac != 0;
        bool h_rdy = (st->deploy_flags & 1u) != 0;
        bool c_rdy = (st->deploy_flags & 2u) != 0;
        m_hud.local_deploy_ready = (st->role == 0) ? h_rdy : c_rdy;
        m_hud.peer_deploy_ready  = (st->role == 0) ? c_rdy : h_rdy;
        m_hud.battle_started     = (st->deploy_flags & 4u) != 0;
        m_hud.rtt_ms = st->rtt_ms;
        m_hud.peer_name = std::string(st->peer_name, strnlen(st->peer_name, sizeof(st->peer_name)));
        if (active) {
            m_hud.status_line = "CO-OP LOCKSTEP ACTIVE";
        } else if (st->peer_connected) {
            m_hud.status_line = m_is_tacgame ? "Waiting for peer to enter battle..." : "Peer connected (in lobby)";
        } else {
            m_hud.status_line = (st->role == 0) ? "HOST: waiting for client..." : "CLIENT: connecting to host...";
        }
        break;
    }
    case proto::MsgType::BattleSeedSync: {
        if (len < sizeof(uint32_t)) break;
        uint32_t seed = 0;
        memcpy(&seed, data, 4);
        m_synced_seed.store(seed);
        m_has_synced_seed.store(true);
        LOG_INFO("Received synced battle seed: 0x%08X", seed);
        break;
    }
    case proto::MsgType::TurnCommit: {
        if (len < sizeof(proto::TurnHeader)) break;
        const auto* hdr = reinterpret_cast<const proto::TurnHeader*>(data);
        CommittedTurn ct;
        ct.turn_id = hdr->turn_id;
        ct.phys_ms = hdr->phys_ms;
        ct.visual_dt = hdr->visual_dt;
        ct.tick_flags = hdr->tick_flags;
        ct.paused = hdr->paused != 0;
        ct.speed_x100 = hdr->speed_x100;

        size_t pos = sizeof(proto::TurnHeader);
        for (uint32_t i = 0; i < hdr->event_count && pos + 4 <= len; ++i) {
            uint32_t ev_len = 0;
            memcpy(&ev_len, data + pos, 4);
            pos += 4;
            if (pos + ev_len > len) break;
            ct.events.emplace_back(data + pos, data + pos + ev_len);
            pos += ev_len;
        }
        std::lock_guard<std::mutex> lk(m_mtx);
        m_committed_turns.push_back(std::move(ct));
        break;
    }
    case proto::MsgType::DesyncAlert: {
        if (len < sizeof(proto::DesyncPayload)) break;
        const auto* ds = reinterpret_cast<const proto::DesyncPayload*>(data);
        LOG_ERROR("!!! DESYNC DETECTED at turn %u: host=0x%08X client=0x%08X !!!",
                  ds->turn_id, ds->host_hash, ds->client_hash);
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.desync_detected = true;
        m_hud.desync_turn = ds->turn_id;
        m_hud.desync_host_hash = ds->host_hash;
        m_hud.desync_client_hash = ds->client_hash;
        m_hud.status_line = "DESYNC DETECTED!";
        break;
    }
    case proto::MsgType::TacImageBegin: {
        if (len < sizeof(proto::TacImageBeginPayload)) break;
        const auto* beg = reinterpret_cast<const proto::TacImageBeginPayload*>(data);
        std::lock_guard<std::mutex> lk(m_mtx);
        m_tac_expected_size = beg->total_size;
        m_tac_expected_crc = beg->crc32;
        m_tac_recv_buf.assign(beg->total_size, 0);
        if (beg->battle_seed) {
            m_synced_seed.store(beg->battle_seed);
            m_has_synced_seed.store(true);
        }
        LOG_INFO("Client receiving tacgame_image.cfgpack (%u bytes, crc=0x%08X)", beg->total_size, beg->crc32);
        break;
    }
    case proto::MsgType::TacImageChunk: {
        if (len < 4) break;
        uint32_t off = 0;
        memcpy(&off, data, 4);
        size_t chunk_len = len - 4;
        std::lock_guard<std::mutex> lk(m_mtx);
        if (off + chunk_len <= m_tac_recv_buf.size()) {
            memcpy(m_tac_recv_buf.data() + off, data + 4, chunk_len);
        }
        break;
    }
    case proto::MsgType::DeployReady: {
        if (len < 1) break;
        uint8_t flags = data[0];
        bool h_rdy = (flags & 1u) != 0;
        bool c_rdy = (flags & 2u) != 0;
        bool started = (flags & 4u) != 0;
        bool is_h = m_is_host.load();
        std::lock_guard<std::mutex> lk(m_mtx);
        m_hud.local_deploy_ready = is_h ? h_rdy : c_rdy;
        m_hud.peer_deploy_ready  = is_h ? c_rdy : h_rdy;
        m_hud.battle_started     = started;
        LOG_INFO("Deploy state updated: host=%d client=%d started=%d",
                 h_rdy ? 1 : 0, c_rdy ? 1 : 0, started ? 1 : 0);
        break;
    }
    case proto::MsgType::StartBattleGo: {
        LOG_INFO("Received StartBattleGo trigger from bridge");
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_hud.local_deploy_ready = true;
            m_hud.peer_deploy_ready = true;
            m_hud.battle_started = true;
        }
        m_pending_start_battle.store(true);
        break;
    }
    case proto::MsgType::TacImageEnd: {
        std::vector<uint8_t> final_buf;
        uint32_t exp_crc = 0;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            final_buf = std::move(m_tac_recv_buf);
            exp_crc = m_tac_expected_crc;
        }
        uint32_t got_crc = proto::crc32_compute(final_buf.data(), final_buf.size());
        if (got_crc != exp_crc) {
            LOG_ERROR("Client tacgame_image CRC mismatch: got=0x%08X exp=0x%08X", got_crc, exp_crc);
            break;
        }
        // Backup existing file once (never clobber user's SP state permanently)
        const char* path = "data\\common\\shared\\config\\tacgame_image.cfgpack";
        const char* bak  = "data\\common\\shared\\config\\tacgame_image.cfgpack.sp_backup";
        if (GetFileAttributesA(bak) == INVALID_FILE_ATTRIBUTES) {
            CopyFileA(path, bak, FALSE);
        }
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(reinterpret_cast<const char*>(final_buf.data()), final_buf.size());
            out.close();
            LOG_INFO("Client wrote synced tacgame_image.cfgpack (%zu bytes, CRC OK)", final_buf.size());
            m_pending_client_launch.store(true);
        } else {
            LOG_ERROR("Client failed writing %s", path);
        }
        break;
    }
    default:
        break;
    }
}

} // namespace gtmf::coop
