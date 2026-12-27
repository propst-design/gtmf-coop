#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>

#include "../common/protocol.h"
#include "../common/azcf_opts.h"
#include "../common/mod_content.h"
#include "../common/launch_args.h"
#include "../common/log.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>
#include <chrono>
#include <iostream>
#include <fstream>

#pragma comment(lib, "ws2_32.lib")

using namespace gtmf::proto;

namespace {

struct NetMsg {
    MsgType type;
    std::vector<uint8_t> payload;
    std::chrono::steady_clock::time_point send_at{};
};

struct TurnBundle {
    bool     has_host   = false;
    bool     has_client = false;
    uint32_t host_prev_hash   = 0;
    uint32_t client_prev_hash = 0;
    uint8_t  paused     = 0;
    uint16_t speed_x100 = 100;
    std::vector<std::vector<uint8_t>> host_events;
    std::vector<std::vector<uint8_t>> client_events;
};

class Bridge {
public:
    bool     is_host = true;
    int      slot = 0;
    uint16_t port = DEFAULT_PORT;
    std::string host_ip = "127.0.0.1";
    std::string player_name = "Player";
    uint32_t step_ms = DEFAULT_STEP_MS;
    uint32_t input_delay = DEFAULT_INPUT_DELAY_TURNS;
    uint32_t auto_start_turn = 0; // optional automated test trigger (0 = disabled)
    uint32_t sim_rtt_ms = 0;      // optional simulated WAN RTT (delays outbound TCP by sim_rtt_ms/2)
    bool     auto_launch_tac = true; // Client auto-launches tacgame when Host starts a battle
    bool     auto_exit_when_no_game = false; // Auto-exit when spawned hidden from in-game menu and game exits/crashes
    uint32_t auto_exit_grace_ms = 4000;      // Grace period with no pipe & no game process before exiting
    std::string watch_exe = "starter_x64.exe";
    std::string client_winpos;       // Optional GTMF_COOP_WINPOS for auto-launched tacgame

    // Client-side tacgame_image.cfgpack receive buffer (handled in Bridge so Client works even without opgame open!)
    std::vector<uint8_t> tac_recv_buf;
    uint32_t tac_expected_size = 0;
    uint32_t tac_expected_crc  = 0;
    uint32_t synced_battle_seed = 0;

    std::atomic<bool> running{true};
    std::atomic<bool> peer_connected{false};
    std::atomic<bool> peer_hello_received{false};
    std::atomic<bool> local_pipe_connected{false};
    std::atomic<bool> tac_launch_in_progress{false};
    std::atomic<bool> local_in_tac{false};
    std::atomic<bool> peer_in_tac{false};
    std::atomic<bool> local_battle_loaded{false};
    std::atomic<bool> peer_battle_loaded{false};
    std::atomic<uint32_t> rtt_ms{0};
    std::atomic<uint8_t>  warn_flags{0};
    std::atomic<uint64_t> last_peer_rx_ms{0};
    uint32_t local_paths_crc = 0;
    std::string local_mods_summary = "VANILLA";
    std::vector<std::string> local_addons;      // load order, folder names
    ModContentPayload        local_content{};   // filled by content_loop
    std::atomic<bool>        content_pending{true};
    std::string local_user_opts_path;
    std::string client_patched_opts_path;
    SimOptsPayload local_sim_opts{};
    SimOptsPayload host_sim_opts{};
    bool           has_host_sim_opts = false;

    // Pre-Battle Settings Comparison, Bidirectional Sync & Agreement state (Protocol v5)
    bool              peer_prebattle_received = false;
    PreBattlePeerInfo peer_prebattle{};
    bool              local_pb_agreed = false;
    bool              pb_review_requested = false;
    bool              was_in_tac_for_restore = false;

    static std::string get_backup_path(const std::string& opts_path) {
        return opts_path + ".coop_backup";
    }

    static bool file_exists(const std::string& path) {
        return !path.empty() && GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    static void read_mods_from_paths_cfgpack(const char* path, std::string& out_summary, uint32_t& out_crc,
                                             std::vector<std::string>& out_names) {
        out_names.clear();
        out_summary = "VANILLA";
        out_crc = crc32_compute("VANILLA", 7);
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return;
        auto sz = static_cast<size_t>(f.tellg());
        if (sz < 0x40 || sz > 4 * 1024 * 1024) return;
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char*>(buf.data()), sz);
        gtmf::azcf::read_user_addons_from_paths(buf.data(), buf.size(), out_summary, out_crc, &out_names);
    }

    bool restore_user_opts_backup_if_present(const char* reason) {
        if (local_user_opts_path.empty()) return false;
        std::string bak = get_backup_path(local_user_opts_path);
        if (!file_exists(bak)) return false;
        if (MoveFileExA(bak.c_str(), local_user_opts_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            LOG_INFO("Restored original '%s' from Co-op backup (%s)",
                     local_user_opts_path.c_str(), reason ? reason : "auto");
            printf("[PRE-BATTLE] Restored original user_opts.cfgpack (%s)\n", reason ? reason : "auto");
            return true;
        }
        LOG_WARN("Failed to restore '%s' from '%s' (err=%lu)",
                 local_user_opts_path.c_str(), bak.c_str(), GetLastError());
        return false;
    }

    void refresh_local_prebattle_locked() {
        read_mods_from_paths_cfgpack("data\\paths.cfgpack", local_mods_summary, local_paths_crc, local_addons);
        content_pending.store(true);
        local_user_opts_path = resolve_user_opts_path();
        local_sim_opts = read_sim_opts_from_cfgpack(local_user_opts_path);
        if (is_host) {
            host_sim_opts = local_sim_opts;
            has_host_sim_opts = (local_sim_opts.valid_mask != 0);
        }
    }

    // Reads mod files off the network threads: addons can be over 1 GB. Unchanged files are cached.
    void content_loop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        gtmf::content::Cache cache;
        uint64_t t0 = 0; // spans passes restarted because the mod list was re-read
        while (running.load()) {
            if (!content_pending.exchange(false)) {
                Sleep(100);
                continue;
            }
            std::vector<std::string> addons;
            {
                std::lock_guard<std::mutex> lk(mtx);
                addons = local_addons;
            }
            if (t0 == 0) t0 = GetTickCount64();
            std::vector<gtmf::content::Item> items;
            ModContentPayload next{};
            try {
                if (!gtmf::content::collect(".", addons, cache, running, items)) return;
            } catch (const std::exception& e) {
                LOG_ERROR("Could not read mod files: %s", e.what());
            }
            gtmf::content::to_wire(items, next);
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (content_pending.load()) continue; // the mod list changed meanwhile
                const uint64_t took = GetTickCount64() - t0;
                t0 = 0;
                if (memcmp(&next, &local_content, sizeof(next)) == 0) continue;
                const bool had = local_content.ready != 0;
                local_content = next;
                if (had) {
                    local_pb_agreed = false;
                    peer_prebattle.agreed = 0;
                }
                std::string list;
                for (const auto& it : items) {
                    char h[16];
                    snprintf(h, sizeof(h), "=%08X ", it.hash);
                    list += it.name + h;
                }
                LOG_INFO("Mod files read in %llu ms (0x%08X): %s", static_cast<unsigned long long>(took),
                         next.total, list.empty() ? "none" : list.c_str());
                send_prebattle_sync_to_peer_locked();
                if (peer_prebattle_received) update_warn_flags_from_prebattle_locked();
                push_prebattle_state_locked();
            }
            push_status_to_mod();
        }
    }

    PreBattlePeerInfo make_local_prebattle_info_locked() const {
        PreBattlePeerInfo info{};
        info.version = PROTOCOL_VERSION;
        info.role = is_host ? 0 : 1;
        info.agreed = local_pb_agreed ? 1 : 0;
        info.mods_crc32 = local_paths_crc;
        info.sim_opts = local_sim_opts;
        info.content = local_content;
        strncpy_s(info.mods_summary, local_mods_summary.c_str(), _TRUNCATE);
        return info;
    }

    PreBattleStatePayload build_prebattle_state_locked() const {
        PreBattleStatePayload st{};
        st.peer_received = peer_prebattle_received ? 1 : 0;
        st.review_requested = pb_review_requested ? 1 : 0;
        st.local_backup_active = file_exists(get_backup_path(local_user_opts_path)) ? 1 : 0;

        if (is_host) {
            st.host_version = PROTOCOL_VERSION;
            st.host_mods_crc = local_paths_crc;
            st.host_opts = local_sim_opts;
            st.host_agreed = local_pb_agreed ? 1 : 0;
            strncpy_s(st.host_mods_summary, local_mods_summary.c_str(), _TRUNCATE);

            if (peer_prebattle_received) {
                st.client_version = peer_prebattle.version;
                st.client_mods_crc = peer_prebattle.mods_crc32;
                st.client_opts = peer_prebattle.sim_opts;
                st.client_agreed = peer_prebattle.agreed ? 1 : 0;
                strncpy_s(st.client_mods_summary, peer_prebattle.mods_summary, _TRUNCATE);
            }
        } else {
            st.client_version = PROTOCOL_VERSION;
            st.client_mods_crc = local_paths_crc;
            st.client_opts = local_sim_opts;
            st.client_agreed = local_pb_agreed ? 1 : 0;
            strncpy_s(st.client_mods_summary, local_mods_summary.c_str(), _TRUNCATE);

            if (peer_prebattle_received) {
                st.host_version = peer_prebattle.version;
                st.host_mods_crc = peer_prebattle.mods_crc32;
                st.host_opts = peer_prebattle.sim_opts;
                st.host_agreed = peer_prebattle.agreed ? 1 : 0;
                strncpy_s(st.host_mods_summary, peer_prebattle.mods_summary, _TRUNCATE);
            }
        }

        uint8_t diffs = 0;
        if (peer_prebattle_received) {
            for (size_t k = 0; k < SIM_OPT_COUNT; ++k) {
                bool hv = (st.host_opts.valid_mask & (1u << k)) != 0;
                bool cv = (st.client_opts.valid_mask & (1u << k)) != 0;
                if (hv && cv && st.host_opts.values[k] != st.client_opts.values[k]) {
                    diffs++;
                }
            }
            bool ver_ok  = (st.host_version == st.client_version);
            const ModContentPayload& hc = is_host ? local_content : peer_prebattle.content;
            const ModContentPayload& cc = is_host ? peer_prebattle.content : local_content;
            std::string why = gtmf::content::describe_diff(hc, cc);
            if (st.host_mods_crc != st.client_mods_crc || !why.empty()) {
                st.mods_state = MODS_DIFFER;
                if (why.empty()) why = "THE ADDON LIST OR ITS ORDER DIFFERS";
                strncpy_s(st.mods_diff, why.c_str(), _TRUNCATE);
            } else if (!hc.ready || !cc.ready) {
                st.mods_state = MODS_CHECKING;
            }
            bool mods_ok = (st.mods_state == MODS_MATCH);
            st.sim_diff_count = diffs;
            st.all_green = (ver_ok && mods_ok && diffs == 0) ? 1 : 0;
        }
        return st;
    }

    void update_warn_flags_from_prebattle_locked() {
        uint8_t wf = 0;
        if (peer_prebattle_received) {
            auto st = build_prebattle_state_locked();
            if (st.host_version != st.client_version) wf |= WARN_VERSION_MISMATCH;
            if (st.mods_state == MODS_DIFFER) wf |= WARN_MODS_MISMATCH;
            if (st.sim_diff_count > 0) wf |= WARN_SIM_OPTS_MISMATCH;
        }
        if (battle_session_aborted) {
            wf |= WARN_PEER_DROPPED_MID_BATTLE;
        }
        warn_flags.store(wf);
    }

    void push_prebattle_state_locked() {
        auto st = build_prebattle_state_locked();
        NetMsg m{MsgType::PreBattleState, std::vector<uint8_t>(sizeof(st)), {}};
        memcpy(m.payload.data(), &st, sizeof(st));
        pipe_outbox.push_back(std::move(m));
    }

    void send_prebattle_sync_to_peer_locked() {
        if (!peer_connected.load()) return;
        auto info = make_local_prebattle_info_locked();
        NetMsg m{MsgType::PreBattleSync, std::vector<uint8_t>(sizeof(info)), {}};
        memcpy(m.payload.data(), &info, sizeof(info));
        queue_peer_locked(std::move(m));
    }

    bool adopt_peer_sim_opts_locked() {
        if (!peer_prebattle_received || peer_prebattle.sim_opts.valid_mask == 0) return false;
        const SimOptsPayload& target = peer_prebattle.sim_opts;
        // Count real differences first (also cleanly skips file writes in 1-PC shared-folder mode!)
        int diff_cnt = 0;
        for (size_t k = 0; k < SIM_OPT_COUNT; ++k) {
            bool lv = (local_sim_opts.valid_mask & (1u << k)) != 0;
            bool tv = (target.valid_mask & (1u << k)) != 0;
            if (lv && tv && local_sim_opts.values[k] != target.values[k]) diff_cnt++;
        }
        if (diff_cnt == 0) {
            local_pb_agreed = true;
            LOG_INFO("Pre-Battle adopt skipped: local user_opts already matches peer (0 diffs)");
            return true;
        }
        std::string bak = get_backup_path(local_user_opts_path);
        if (!file_exists(bak)) {
            if (!CopyFileA(local_user_opts_path.c_str(), bak.c_str(), TRUE)) {
                LOG_WARN("Pre-Battle backup failed ('%s' -> '%s', err=%lu) -> aborting adopt to protect user settings",
                         local_user_opts_path.c_str(), bak.c_str(), GetLastError());
                return false;
            }
            LOG_INFO("Backed up original user_opts to '%s'", bak.c_str());
        }
        int patched = 0, missing = 0;
        if (!write_patched_user_opts(local_user_opts_path, local_user_opts_path, target, patched, missing)) {
            LOG_WARN("Pre-Battle adopt patch failed for '%s'", local_user_opts_path.c_str());
            return false;
        }
        local_sim_opts = read_sim_opts_from_cfgpack(local_user_opts_path);
        if (!is_host) {
            host_sim_opts = target;
            has_host_sim_opts = true;
            // Also keep the sidecar override file updated as a secondary safety belt
            char dst_path[128];
            snprintf(dst_path, sizeof(dst_path), "gtmf_coop\\coop_user_opts_slot%d.cfgpack", slot);
            int p2 = 0, m2 = 0;
            if (write_patched_user_opts(local_user_opts_path, dst_path, target, p2, m2)) {
                client_patched_opts_path = dst_path;
            }
        } else {
            host_sim_opts = local_sim_opts;
            has_host_sim_opts = true;
        }
        local_pb_agreed = true;
        pb_review_requested = false;
        LOG_INFO("Pre-Battle adopted peer's sim opts into '%s' (patched=%d, missing=%d) -> backup active",
                 local_user_opts_path.c_str(), patched, missing);
        printf("[PRE-BATTLE] Adopted %s's gameplay settings (%d changed; original backed up & auto-restores after battle)\n",
               is_host ? "Client" : "Host", patched);
        return true;
    }

    static std::string resolve_user_opts_path() {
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
                if (e > b) {
                    profile_id = val.substr(b, e - b);
                    break;
                }
            }
        }
        std::string cand = "users\\profiles\\" + profile_id + "\\user_opts.cfgpack";
        if (GetFileAttributesA(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
        return "users\\profiles\\cloud\\user_opts.cfgpack";
    }

    static SimOptsPayload read_sim_opts_from_cfgpack(const std::string& path) {
        SimOptsPayload out{};
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return out;
        auto sz = static_cast<size_t>(f.tellg());
        if (sz < 0x40 || sz > 4 * 1024 * 1024) return out;
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char*>(buf.data()), sz);
        return gtmf::azcf::read_sim_opts_from_buffer(buf.data(), buf.size());
    }

    static bool write_patched_user_opts(const std::string& src_path, const std::string& dst_path,
                                        const SimOptsPayload& host_opts, int& out_patched, int& out_missing) {
        out_patched = 0;
        out_missing = 0;
        std::ifstream f(src_path, std::ios::binary | std::ios::ate);
        if (!f) return false;
        auto sz = static_cast<size_t>(f.tellg());
        if (sz < 0x40 || sz > 4 * 1024 * 1024) return false;
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char*>(buf.data()), sz);
        f.close();
        if (memcmp(buf.data(), "AZCF", 4) != 0) return false;

        int found = 0;
        out_patched = gtmf::azcf::patch_sim_opts_in_buffer(
            buf.data(), buf.size(), &host_opts, &found, &out_missing, nullptr, nullptr);
        if (found == 0 && host_opts.valid_mask != 0) return false;

        CreateDirectoryA("gtmf_coop", nullptr);
        std::string tmp = dst_path + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(buf.data()), buf.size());
        out.close();
        return MoveFileExA(tmp.c_str(), dst_path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    static std::string format_sim_opts(const SimOptsPayload& o) {
        std::string s;
        for (size_t k = 0; k < SIM_OPT_COUNT; ++k) {
            if ((o.valid_mask & (1u << k)) == 0) continue;
            if (!s.empty()) s += " ";
            s += kSimOptNames[k];
            s += "=";
            s += std::to_string(o.values[k]);
        }
        return s;
    }

    static uint32_t compute_file_crc32(const char* path) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return 0;
        auto sz = static_cast<size_t>(f.tellg());
        if (sz == 0 || sz > 16 * 1024 * 1024) return 0;
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char*>(buf.data()), sz);
        return crc32_compute(buf.data(), buf.size());
    }

    std::mutex mtx;
    std::string peer_name = "Peer";
    SOCKET listen_sock = INVALID_SOCKET;
    SOCKET peer_sock = INVALID_SOCKET;
    std::deque<NetMsg> peer_outbox;
    std::deque<NetMsg> pipe_outbox;

    // Lockstep state
    bool     lockstep_running = false;
    bool     battle_session_aborted = false; // Set on mid-battle peer drop; prevents Turn-0 reset on stray reconnect!
    bool     host_deploy_ready = false;
    bool     client_deploy_ready = false;
    bool     battle_started = false;
    uint32_t next_send_turn   = 0;
    uint32_t next_commit_turn = 0;
    bool     desired_paused   = false;
    uint16_t desired_speed    = 100;
    uint32_t last_local_hash  = 0;
    uint32_t last_local_hash_turn = 0xFFFFFFFFu;
    std::vector<std::vector<uint8_t>> pending_local_events;
    // Atomic End-Placement (sub=1) + Start-Battle (sub=2) staging so the pair NEVER splits across two turns!
    std::vector<uint8_t> staged_placement_sub1;
    std::chrono::steady_clock::time_point staged_placement_at{};
    std::map<uint32_t, TurnBundle> turns;
    std::map<uint32_t, uint32_t> local_hashes;
    std::map<uint32_t, uint32_t> remote_hashes;

    std::chrono::steady_clock::time_point next_peer_send_time() const {
        if (sim_rtt_ms == 0) return std::chrono::steady_clock::time_point{};
        return std::chrono::steady_clock::now() + std::chrono::milliseconds(sim_rtt_ms / 2);
    }

    void queue_peer_locked(NetMsg m) {
        if (sim_rtt_ms > 0) m.send_at = next_peer_send_time();
        peer_outbox.push_back(std::move(m));
    }

    void queue_peer(MsgType t, const void* data, size_t len) {
        NetMsg m{t, {}, next_peer_send_time()};
        if (data && len) m.payload.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
        std::lock_guard<std::mutex> lk(mtx);
        peer_outbox.push_back(std::move(m));
    }

    void queue_pipe(MsgType t, const void* data, size_t len) {
        NetMsg m{t, {}, {}};
        if (data && len) m.payload.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
        std::lock_guard<std::mutex> lk(mtx);
        pipe_outbox.push_back(std::move(m));
    }

    uint8_t compute_deploy_flags_locked() const {
        return static_cast<uint8_t>((host_deploy_ready ? 1u : 0u) |
                                    (client_deploy_ready ? 2u : 0u) |
                                    (battle_started ? 4u : 0u));
    }

    static bool is_process_running(const char* exe_name) {
        if (!exe_name || !exe_name[0]) return false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return true; // Fail safe on transient snapshot error
        PROCESSENTRY32 pe{};
        pe.dwSize = sizeof(pe);
        bool found = false;
        if (Process32First(snap, &pe)) {
            do {
                if (_stricmp(pe.szExeFile, exe_name) == 0) {
                    found = true;
                    break;
                }
            } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
        return found;
    }

    void request_shutdown(const char* reason) {
        if (!running.exchange(false)) return;
        LOG_INFO("Bridge shutting down: %s", reason ? reason : "requested");
        printf("[BRIDGE] Shutting down (%s)...\n", reason ? reason : "requested");
        {
            std::lock_guard<std::mutex> lk(mtx);
            restore_user_opts_backup_if_present("bridge shutdown");
        }
        SOCKET ls = INVALID_SOCKET;
        SOCKET ps = INVALID_SOCKET;
        {
            std::lock_guard<std::mutex> lk(mtx);
            ls = listen_sock;
            listen_sock = INVALID_SOCKET;
            ps = peer_sock;
            peer_sock = INVALID_SOCKET;
        }
        if (ls != INVALID_SOCKET) {
            closesocket(ls);
        }
        if (ps != INVALID_SOCKET) {
            shutdown(ps, SD_BOTH);
            closesocket(ps);
        }
    }

    void watchdog_loop() {
        auto no_game_since = std::chrono::steady_clock::time_point{};
        bool tracking_absence = false;
        while (running.load()) {
            Sleep(250);
            if (!running.load()) break;

            if (local_pipe_connected.load() || tac_launch_in_progress.load() ||
                is_process_running(watch_exe.c_str())) {
                tracking_absence = false;
                continue;
            }

            auto now = std::chrono::steady_clock::now();
            if (!tracking_absence) {
                tracking_absence = true;
                no_game_since = now;
            } else {
                auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - no_game_since).count();
                if (elapsed_ms >= static_cast<long long>(auto_exit_grace_ms)) {
                    LOG_INFO("No %s process running for %lldms (pipe disconnected) -> auto-exiting bridge",
                             watch_exe.c_str(), elapsed_ms);
                    request_shutdown("game exited or crashed");
                    break;
                }
            }
        }
    }

    void launch_client_tacgame_async() {
        int my_slot = slot;
        std::string wp = client_winpos;
        tac_launch_in_progress.store(true);
        std::thread([this, my_slot, wp]() {
            struct LaunchGuard {
                std::atomic<bool>& flag;
                ~LaunchGuard() { flag.store(false); }
            } guard{tac_launch_in_progress};
            // If Client opgame is currently holding the pipe, wait briefly for it to exit cleanly
            if (local_pipe_connected.load() && !local_in_tac.load()) {
                for (int i = 0; i < 40 && local_pipe_connected.load(); ++i) {
                    Sleep(50);
                }
            }
            if (local_in_tac.load()) {
                printf("[HANDOFF] Client is already in tacgame; skipping auto-launch.\n");
                return;
            }
            SetEnvironmentVariableA("SteamAppId", "312980");
            char slot_str[16];
            snprintf(slot_str, sizeof(slot_str), "%d", my_slot);
            SetEnvironmentVariableA("GTMF_COOP_SLOT", slot_str);
            if (!wp.empty()) {
                SetEnvironmentVariableA("GTMF_COOP_WINPOS", wp.c_str());
            }
            std::string opts_override;
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (!is_host && !client_patched_opts_path.empty()) {
                    opts_override = client_patched_opts_path;
                }
            }
            if (!opts_override.empty()) {
                SetEnvironmentVariableA("GTMF_COOP_USER_OPTS_OVERRIDE", opts_override.c_str());
            } else {
                SetEnvironmentVariableA("GTMF_COOP_USER_OPTS_OVERRIDE", nullptr);
            }
            STARTUPINFOA si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            std::string cmd = gtmf::launch_args::with_deterministic_mode("\"starter_x64.exe\" root\\programs\\tacgame.progpack");
            printf("[HANDOFF] Launching %s tactical battle: %s (slot=%d)\n",
                   is_host ? "Host" : "Client", cmd.c_str(), my_slot);
            LOG_INFO("%s bridge launching tacgame (slot=%d)", is_host ? "Host" : "Client", my_slot);
            if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            } else {
                printf("[HANDOFF] ERROR: CreateProcessA failed (%lu)!\n", GetLastError());
                LOG_ERROR("Client bridge failed to launch tacgame (%lu)", GetLastError());
            }
        }).detach();
    }

    void handle_client_tac_image_end() {
        std::vector<uint8_t> final_buf;
        uint32_t exp_crc = 0;
        {
            std::lock_guard<std::mutex> lk(mtx);
            final_buf = std::move(tac_recv_buf);
            exp_crc = tac_expected_crc;
        }
        uint32_t got_crc = crc32_compute(final_buf.data(), final_buf.size());
        if (final_buf.empty() || got_crc != exp_crc) {
            printf("[HANDOFF] ERROR: tacgame_image CRC mismatch (got=0x%08X exp=0x%08X, %zu bytes)\n",
                   got_crc, exp_crc, final_buf.size());
            LOG_ERROR("tacgame_image CRC mismatch got=0x%08X exp=0x%08X", got_crc, exp_crc);
            return;
        }

        const char* path = "data\\common\\shared\\config\\tacgame_image.cfgpack";
        const char* tmp  = "data\\common\\shared\\config\\tacgame_image.cfgpack.coop_tmp";
        const char* bak  = "data\\common\\shared\\config\\tacgame_image.cfgpack.sp_backup";

        // 1-PC shared-folder safety: if existing file already matches Host's exact bytes/CRC, skip overwriting!
        bool already_identical = false;
        {
            std::ifstream existing(path, std::ios::binary | std::ios::ate);
            if (existing) {
                auto esz = static_cast<size_t>(existing.tellg());
                if (esz == final_buf.size()) {
                    existing.seekg(0);
                    std::vector<uint8_t> ebuf(esz);
                    existing.read(reinterpret_cast<char*>(ebuf.data()), esz);
                    if (crc32_compute(ebuf.data(), ebuf.size()) == exp_crc) {
                        already_identical = true;
                    }
                }
            }
        }

        if (already_identical) {
            printf("[HANDOFF] tacgame_image.cfgpack already matches Host CRC 0x%08X (%zu bytes, shared dir) -> ready!\n",
                   exp_crc, final_buf.size());
            LOG_INFO("Client tacgame_image already matches CRC 0x%08X (1-PC safe skip)", exp_crc);
        } else {
            if (GetFileAttributesA(bak) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
                CopyFileA(path, bak, FALSE);
            }
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) {
                printf("[HANDOFF] ERROR: Failed to write %s\n", tmp);
                LOG_ERROR("Failed to write %s", tmp);
                return;
            }
            out.write(reinterpret_cast<const char*>(final_buf.data()), final_buf.size());
            out.close();
            if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
                printf("[HANDOFF] ERROR: MoveFileExA to %s failed (%lu)\n", path, GetLastError());
                LOG_ERROR("MoveFileExA failed (%lu)", GetLastError());
                return;
            }
            printf("[HANDOFF] Wrote synced tacgame_image.cfgpack (%zu bytes, CRC 0x%08X OK)\n",
                   final_buf.size(), exp_crc);
            LOG_INFO("Client bridge wrote synced tacgame_image.cfgpack (%zu bytes, CRC=0x%08X)",
                     final_buf.size(), exp_crc);
        }

        // Notify Client opgame (if open) to close cleanly, then auto-launch tacgame!
        if (local_pipe_connected.load() && !local_in_tac.load()) {
            queue_pipe(MsgType::TacImageEnd, nullptr, 0);
        }
        if (auto_launch_tac) {
            launch_client_tacgame_async();
        }
    }

    void push_status_to_mod() {
        PeerStatusPayload st{};
        st.role = is_host ? 0 : 1;
        st.peer_connected = peer_connected.load() ? 1 : 0;
        {
            std::lock_guard<std::mutex> lk(mtx);
            st.peer_in_tac = (!battle_session_aborted && local_battle_loaded.load() &&
                              peer_battle_loaded.load() && peer_hello_received.load()) ? 1 : 0;
            st.rtt_ms = rtt_ms.load();
            st.warn_flags = warn_flags.load();
            st.step_ms = step_ms;
            st.input_delay = input_delay;
            st.deploy_flags = compute_deploy_flags_locked();
            strncpy_s(st.peer_name, peer_name.c_str(), _TRUNCATE);
        }
        queue_pipe(MsgType::PeerStatus, &st, sizeof(st));
    }

    void broadcast_deploy_flags_locked() {
        uint8_t flags = compute_deploy_flags_locked();
        NetMsg mp{MsgType::DeployReady, {flags}};
        pipe_outbox.push_back(mp);
        if (is_host) {
            queue_peer_locked(mp);
        }
    }

    void reset_lockstep_session_locked() {
        turns.clear();
        local_hashes.clear();
        remote_hashes.clear();
        pending_local_events.clear();
        staged_placement_sub1.clear();
        host_deploy_ready = false;
        client_deploy_ready = false;
        battle_started = false;
        next_send_turn = 0;
        next_commit_turn = 0;
        desired_paused = false;
        desired_speed = 100;
        last_local_hash = 0;
        last_local_hash_turn = 0xFFFFFFFFu;
        if (battle_session_aborted) {
            lockstep_running = false;
            LOG_INFO("Skipping lockstep restart: previous battle ended by mid-battle disconnect (start a fresh battle to resume Co-op)");
            return;
        }
        lockstep_running = (peer_connected.load() && peer_hello_received.load() &&
                            local_battle_loaded.load() && peer_battle_loaded.load());
        if (lockstep_running) {
            printf("[CO-OP] Both peers finished loading -> LOCKSTEP STARTING (step=%ums, delay=%u turns)\n",
                   step_ms, input_delay);
            LOG_INFO("Lockstep session started (step=%ums, delay=%u)", step_ms, input_delay);
            // Pre-seed initial empty turns 0..input_delay-1 so lockstep starts smoothly
            for (uint32_t t = 0; t < input_delay; ++t) {
                TurnBundle& b = turns[t];
                b.has_host = true;
                b.has_client = true;
                b.paused = 0;
                b.speed_x100 = 100;
            }
            next_send_turn = input_delay;
            try_commit_turns_locked();
        }
    }

    static std::vector<uint8_t> encode_turn_packet(uint32_t turn_id, uint32_t phys_ms, float vdt,
                                                   uint8_t paused, uint16_t speed_x100, uint32_t prev_hash,
                                                   const std::vector<std::vector<uint8_t>>& evs) {
        size_t total = sizeof(TurnHeader);
        for (const auto& e : evs) total += 4 + e.size();
        std::vector<uint8_t> buf(total);
        TurnHeader hdr{};
        hdr.turn_id = turn_id;
        hdr.phys_ms = phys_ms;
        hdr.visual_dt = vdt;
        hdr.tick_flags = paused ? 7u : 3u;
        hdr.paused = paused;
        hdr.speed_x100 = speed_x100;
        hdr.prev_turn_hash = prev_hash;
        hdr.event_count = static_cast<uint32_t>(evs.size());
        memcpy(buf.data(), &hdr, sizeof(hdr));
        size_t pos = sizeof(hdr);
        for (const auto& e : evs) {
            uint32_t n = static_cast<uint32_t>(e.size());
            memcpy(buf.data() + pos, &n, 4); pos += 4;
            if (n) { memcpy(buf.data() + pos, e.data(), n); pos += n; }
        }
        return buf;
    }

    void check_hash_locked(uint32_t turn_id) {
        auto it_l = local_hashes.find(turn_id);
        auto it_r = remote_hashes.find(turn_id);
        if (it_l == local_hashes.end() || it_r == remote_hashes.end()) return;
        uint32_t lh = it_l->second;
        uint32_t rh = it_r->second;
        if (lh != 0 && rh != 0 && lh != rh) {
            DesyncPayload dp{};
            dp.turn_id = turn_id;
            dp.host_hash = is_host ? lh : rh;
            dp.client_hash = is_host ? rh : lh;
            printf("[DESYNC!!] Turn %u: HOST=0x%08X CLIENT=0x%08X\n",
                   dp.turn_id, dp.host_hash, dp.client_hash);
            LOG_ERROR("DESYNC at turn %u: HOST=0x%08X CLIENT=0x%08X",
                      dp.turn_id, dp.host_hash, dp.client_hash);
            NetMsg m{MsgType::DesyncAlert, std::vector<uint8_t>(sizeof(dp))};
            memcpy(m.payload.data(), &dp, sizeof(dp));
            pipe_outbox.push_back(std::move(m));
        } else if ((turn_id % 20) == 0 && lh != 0) {
            printf("[SYNC OK] Turn %u DT1=0x%08X (RTT=%ums)\n", turn_id, lh, rtt_ms.load());
            if ((turn_id % 100) == 0) LOG_INFO("Both PCs match at turn %u (0x%08X)", turn_id, lh);
        }
        local_hashes.erase(it_l);
        remote_hashes.erase(it_r);
    }

    void try_commit_turns_locked() {
        while (lockstep_running) {
            auto it = turns.find(next_commit_turn);
            if (it == turns.end() || !it->second.has_host || !it->second.has_client) break;
            TurnBundle b = std::move(it->second);
            turns.erase(it);

            std::vector<std::vector<uint8_t>> combined;
            combined.reserve(b.host_events.size() + b.client_events.size());
            for (auto& e : b.host_events) combined.push_back(std::move(e));
            for (auto& e : b.client_events) combined.push_back(std::move(e));

            float speed_mul = (b.speed_x100 > 0) ? (b.speed_x100 / 100.0f) : 1.0f;
            uint32_t eff_ms = b.paused ? 0 : static_cast<uint32_t>(step_ms * speed_mul + 0.5f);
            if (!b.paused && eff_ms == 0) eff_ms = 10;
            float eff_vdt = eff_ms / 1000.0f;

            auto pkt = encode_turn_packet(next_commit_turn, eff_ms, eff_vdt,
                                          b.paused, b.speed_x100, 0, combined);
            pipe_outbox.push_back({MsgType::TurnCommit, std::move(pkt)});
            next_commit_turn++;
        }
    }

    void lockstep_pacing_loop() {
        auto last_ping = std::chrono::steady_clock::now();
        while (running.load()) {
            auto now = std::chrono::steady_clock::now();
            if (peer_connected.load()) {
                uint64_t now_tick = GetTickCount64();
                uint64_t last_rx = last_peer_rx_ms.load();
                uint64_t timeout_ms = local_in_tac.load() ? 8000ULL : 15000ULL;
                if (last_rx > 0 && now_tick > last_rx && (now_tick - last_rx) >= timeout_ms) {
                    SOCKET dead = INVALID_SOCKET;
                    {
                        std::lock_guard<std::mutex> lk(mtx);
                        dead = peer_sock;
                    }
                    if (dead != INVALID_SOCKET) {
                        LOG_WARN("Peer liveness timeout (%llu ms without packets) -> closing stalled TCP session",
                                 static_cast<unsigned long long>(now_tick - last_rx));
                        shutdown(dead, SD_BOTH);
                        closesocket(dead);
                        last_peer_rx_ms.store(now_tick);
                    }
                }
            }
            if (peer_connected.load() &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ping).count() >= 1000) {
                last_ping = now;
                uint64_t ts = std::chrono::duration_cast<std::chrono::microseconds>(
                    now.time_since_epoch()).count();
                queue_peer(MsgType::Ping, &ts, sizeof(ts));
                push_status_to_mod();
            }

            {
                std::lock_guard<std::mutex> lk(mtx);
                if (lockstep_running) {
                    // Safety fallback: if a staged sub=1 End-Placement blob waited >2s without sub=2, flush it
                    if (!staged_placement_sub1.empty() &&
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - staged_placement_at).count() >= 2000) {
                        LOG_WARN("Flushing staged PlacementBlob sub=1 after 2s timeout without sub=2");
                        pending_local_events.push_back(std::move(staged_placement_sub1));
                        staged_placement_sub1.clear();
                    }
                    // Gate against actual executed turn so bridge never runs ahead of a slow client
                    uint32_t exec_ref = (last_local_hash_turn == 0xFFFFFFFFu) ? 0 : (last_local_hash_turn + 1);
                    uint32_t limit = (exec_ref < next_commit_turn ? exec_ref : next_commit_turn) + input_delay + 2;
                    if (next_send_turn <= limit) {
                        uint32_t t = next_send_turn++;
                        auto evs = std::move(pending_local_events);
                        pending_local_events.clear();

                        uint32_t prev_h = last_local_hash;
                        auto pkt = encode_turn_packet(t, step_ms, step_ms / 1000.0f,
                                                      desired_paused ? 1 : 0, desired_speed, prev_h, evs);

                        TurnBundle& b = turns[t];
                        if (is_host) {
                            b.has_host = true;
                            b.paused = desired_paused ? 1 : 0;
                            b.speed_x100 = desired_speed;
                            b.host_prev_hash = prev_h;
                            b.host_events = evs;
                        } else {
                            b.has_client = true;
                            b.client_prev_hash = prev_h;
                            b.client_events = evs;
                        }
                        queue_peer_locked({MsgType::TurnInput, std::move(pkt), {}});
                        try_commit_turns_locked();

                        if (is_host && !battle_started && auto_start_turn > 0 && t == auto_start_turn) {
                            printf("[CO-OP] Auto-triggering synchronized End Placement + Start Battle at turn %u\n", t);
                            host_deploy_ready = true;
                            client_deploy_ready = true;
                            battle_started = true;
                            broadcast_deploy_flags_locked();
                            pipe_outbox.push_back({MsgType::StartBattleGo, {}});
                        }
                    }
                }
            }
            Sleep(step_ms);
        }
    }

    void handle_mod_msg(MsgType type, const uint8_t* data, size_t len) {
        switch (type) {
        case MsgType::ProcessAttached: {
            if (len < sizeof(ProcessAttachedPayload)) break;
            const auto* p = reinterpret_cast<const ProcessAttachedPayload*>(data);
            bool now_tac = (p->is_tacgame != 0);
            local_in_tac.store(now_tac);
            local_battle_loaded.store(false);
            printf("[MOD] Attached PID=%u mode=%s\n", p->pid, now_tac ? "TACGAME" : "OPGAME");
            queue_peer(MsgType::ProcessAttached, data, len);
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (was_in_tac_for_restore && !now_tac) {
                    restore_user_opts_backup_if_present("battle finished -> returned to menu");
                }
                was_in_tac_for_restore = now_tac;
                refresh_local_prebattle_locked();
                battle_session_aborted = false;
                update_warn_flags_from_prebattle_locked();
                reset_lockstep_session_locked();
                if (!is_host && now_tac) {
                    if (synced_battle_seed != 0) {
                        NetMsg sm{MsgType::BattleSeedSync, std::vector<uint8_t>(4)};
                        memcpy(sm.payload.data(), &synced_battle_seed, 4);
                        pipe_outbox.push_back(std::move(sm));
                    }
                    if (has_host_sim_opts) {
                        NetMsg om{MsgType::SimOptsSync, std::vector<uint8_t>(sizeof(SimOptsPayload))};
                        memcpy(om.payload.data(), &host_sim_opts, sizeof(SimOptsPayload));
                        pipe_outbox.push_back(std::move(om));
                    }
                }
                send_prebattle_sync_to_peer_locked();
                push_prebattle_state_locked();
            }
            push_status_to_mod();
            break;
        }
        case MsgType::BattleLoaded: {
            local_battle_loaded.store(true);
            printf("[MOD] Local battle loaded (Frame 1 ready)!\n");
            queue_peer(MsgType::BattleLoaded, nullptr, 0);
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (!lockstep_running) reset_lockstep_session_locked();
            }
            push_status_to_mod();
            break;
        }
        case MsgType::LocalOrderCaptured: {
            std::lock_guard<std::mutex> lk(mtx);
            pending_local_events.emplace_back(data, data + len);
            printf("[MOD] Queued local ORDER (%zu bytes) for lockstep turn %u\n", len, next_send_turn);
            break;
        }
        case MsgType::PlacementBlob: {
            std::lock_guard<std::mutex> lk(mtx);
            uint32_t kind = 0, sub = 0;
            if (len >= 8) {
                memcpy(&kind, data, 4);
                memcpy(&sub, data + 4, 4);
            }
            if (kind == 2 && sub == 1) {
                // Hold End-Placement (sub=1) until Start-Battle (sub=2) arrives so BOTH execute
                // atomically in the EXACT same lockstep turn (prevents Turn N/N+1 split desync!).
                staged_placement_sub1.assign(data, data + len);
                staged_placement_at = std::chrono::steady_clock::now();
                LOG_INFO("Staged PlacementBlob sub=1 (%zu bytes) awaiting atomic sub=2 bundle", len);
                break;
            }
            if (kind == 2 && sub == 2 && !staged_placement_sub1.empty()) {
                size_t s1_len = staged_placement_sub1.size();
                pending_local_events.push_back(std::move(staged_placement_sub1));
                staged_placement_sub1.clear();
                pending_local_events.emplace_back(data, data + len);
                printf("[MOD] Queued ATOMIC PHASE/PLACEMENT pair (sub=1 %zuB + sub=2 %zuB) for lockstep turn %u\n",
                       s1_len, len, next_send_turn);
                LOG_INFO("Queued ATOMIC PlacementBlob pair (sub=1 %zuB + sub=2 %zuB) for turn %u (next_commit=%u, exec_turn=%u)",
                         s1_len, len, next_send_turn, next_commit_turn, last_local_hash_turn);
                break;
            }
            pending_local_events.emplace_back(data, data + len);
            printf("[MOD] Queued local PHASE/PLACEMENT (sub=%u, %zu bytes) for lockstep turn %u\n",
                   sub, len, next_send_turn);
            LOG_INFO("Queued PlacementBlob (sub=%u, %zu bytes) for turn %u (next_commit=%u, exec_turn=%u)",
                     sub, len, next_send_turn, next_commit_turn, last_local_hash_turn);
            break;
        }
        case MsgType::LocalControlReq: {
            if (len < sizeof(LocalControlPayload)) break;
            const auto* c = reinterpret_cast<const LocalControlPayload*>(data);
            if (is_host) {
                std::lock_guard<std::mutex> lk(mtx);
                if (c->kind == 1) desired_paused = !desired_paused;
                else if (c->kind == 2 && c->speed_x100 > 0) desired_speed = c->speed_x100;
                else if (c->kind == 3 && !battle_started) {
                    host_deploy_ready = !host_deploy_ready;
                    printf("[DEPLOY] Host ready=%d (Client ready=%d)\n",
                           host_deploy_ready ? 1 : 0, client_deploy_ready ? 1 : 0);
                    LOG_INFO("Deploy ready update: host=%d client=%d", host_deploy_ready ? 1 : 0, client_deploy_ready ? 1 : 0);
                    if (host_deploy_ready && client_deploy_ready) {
                        battle_started = true;
                        printf("[DEPLOY] Both players READY -> starting battle synchronously!\n");
                        LOG_INFO("Both players READY -> sending StartBattleGo to Host mod");
                        pipe_outbox.push_back({MsgType::StartBattleGo, {}});
                    }
                    broadcast_deploy_flags_locked();
                    break;
                } else if (c->kind == 4) { // host mod refused to start: the two deployments differ
                    battle_started = false;
                    host_deploy_ready = false;
                    client_deploy_ready = false;
                    printf("[DEPLOY] Battle start held: squads do not match on the two PCs\n");
                    LOG_WARN("Battle start held by host mod: deployments differ");
                    broadcast_deploy_flags_locked();
                    break;
                }
                printf("[CTRL] Host applied control kind=%u paused=%d speed=%.2fx\n",
                       c->kind, desired_paused ? 1 : 0, desired_speed / 100.0f);
            } else {
                queue_peer(MsgType::LocalControlReq, data, len);
            }
            break;
        }
        case MsgType::TurnDone: {
            if (len < sizeof(TurnDonePayload)) break;
            const auto* td = reinterpret_cast<const TurnDonePayload*>(data);
            // Forward exact (turn_id, dt1_hash) peer-to-peer for 1-to-1 per-turn verification!
            queue_peer(MsgType::TurnDone, data, len);
            std::lock_guard<std::mutex> lk(mtx);
            last_local_hash = td->dt1_hash;
            last_local_hash_turn = td->turn_id;
            local_hashes[td->turn_id] = td->dt1_hash;
            check_hash_locked(td->turn_id);
            break;
        }
        case MsgType::BattleSeedSync: {
            if (len >= 4) {
                std::lock_guard<std::mutex> lk(mtx);
                memcpy(&synced_battle_seed, data, 4);
                LOG_INFO("Host cached battle_seed=0x%08X and forwarding to peer", synced_battle_seed);
            }
            queue_peer(type, data, len);
            break;
        }
        case MsgType::TacImageBegin:
        case MsgType::TacImageChunk:
        case MsgType::TacImageEnd:
        case MsgType::PeerPresence:
        case MsgType::TacticalPing:
        case MsgType::PlatoonClaim:
        case MsgType::PeerOrderFlash:
        case MsgType::DiagEnv:
        case MsgType::DiagDigest:
        case MsgType::DiagSnapshot: {
            // Forward handoff & out-of-band diegetic marker packets directly to remote peer
            queue_peer(type, data, len);
            break;
        }
        case MsgType::PreBattleAction: {
            if (len < sizeof(PreBattleActionPayload)) break;
            const auto* act = reinterpret_cast<const PreBattleActionPayload*>(data);
            {
                std::lock_guard<std::mutex> lk(mtx);
                switch (act->action) {
                case PB_ACT_RESCAN: {
                    SimOptsPayload prev_opts = local_sim_opts;
                    uint32_t prev_mods = local_paths_crc;
                    refresh_local_prebattle_locked();
                    if (memcmp(&prev_opts, &local_sim_opts, sizeof(prev_opts)) != 0 || prev_mods != local_paths_crc) {
                        local_pb_agreed = false;
                        peer_prebattle.agreed = 0;
                    }
                    LOG_INFO("Pre-Battle RESCAN: mods='%s' (0x%08X) opts=[%s]",
                             local_mods_summary.c_str(), local_paths_crc, format_sim_opts(local_sim_opts).c_str());
                    send_prebattle_sync_to_peer_locked();
                    update_warn_flags_from_prebattle_locked();
                    push_prebattle_state_locked();
                    break;
                }
                case PB_ACT_ADOPT_PEER: {
                    if (adopt_peer_sim_opts_locked()) {
                        send_prebattle_sync_to_peer_locked();
                        update_warn_flags_from_prebattle_locked();
                        push_prebattle_state_locked();
                    }
                    break;
                }
                case PB_ACT_RESTORE_BACKUP: {
                    if (restore_user_opts_backup_if_present("user requested restore")) {
                        refresh_local_prebattle_locked();
                        local_pb_agreed = false;
                        peer_prebattle.agreed = 0;
                        send_prebattle_sync_to_peer_locked();
                        update_warn_flags_from_prebattle_locked();
                        push_prebattle_state_locked();
                    }
                    break;
                }
                case PB_ACT_TOGGLE_AGREE: {
                    local_pb_agreed = !local_pb_agreed;
                    LOG_INFO("Pre-Battle local agreed toggled -> %d", local_pb_agreed ? 1 : 0);
                    send_prebattle_sync_to_peer_locked();
                    push_prebattle_state_locked();
                    break;
                }
                case PB_ACT_REQUEST_REVIEW: {
                    pb_review_requested = true;
                    queue_peer_locked({MsgType::PreBattleAction, std::vector<uint8_t>(data, data + len), {}});
                    push_prebattle_state_locked();
                    break;
                }
                case PB_ACT_CLEAR_REVIEW: {
                    pb_review_requested = false;
                    push_prebattle_state_locked();
                    break;
                }
                default: break;
                }
            }
            push_status_to_mod();
            break;
        }
        case MsgType::ShutdownBridge: {
            printf("[MOD] Shutdown requested from in-game Co-op menu -> stopping bridge.\n");
            request_shutdown("in-game menu disconnect");
            break;
        }
        default:
            break;
        }
    }

    void handle_peer_msg(MsgType type, const uint8_t* data, size_t len) {
        switch (type) {
        case MsgType::Hello: {
            if (len < HELLO_PAYLOAD_V1_SIZE) break;
            const auto* h = reinterpret_cast<const HelloPayload*>(data);
            uint8_t wf = 0;
            if (h->version != PROTOCOL_VERSION) {
                wf |= WARN_VERSION_MISMATCH;
                printf("[NET] WARNING: Protocol version mismatch (local=%u peer=%u) -- update Co-op mod on both PCs!\n",
                       PROTOCOL_VERSION, h->version);
                LOG_ERROR("Protocol version mismatch: local=%u peer=%u", PROTOCOL_VERSION, h->version);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                peer_name = std::string(h->name, strnlen(h->name, sizeof(h->name)));
                if (len >= HELLO_PAYLOAD_V2_SIZE) {
                    // Client ALWAYS adopts Host's authoritative step_ms & input_delay so mismatch deadlocks are impossible!
                    if (!is_host && h->role == 0) {
                        uint32_t old_step = step_ms;
                        uint32_t old_delay = input_delay;
                        if (h->step_ms >= 20 && h->step_ms <= 200) step_ms = h->step_ms;
                        if (h->input_delay >= 1 && h->input_delay <= 20) input_delay = h->input_delay;
                        if (step_ms != old_step || input_delay != old_delay) {
                            printf("[NET] Adopted Host lockstep params: step=%ums delay=%u (local was step=%ums delay=%u)\n",
                                   step_ms, input_delay, old_step, old_delay);
                            LOG_INFO("Adopted Host lockstep params: step=%ums delay=%u (was step=%ums delay=%u)",
                                     step_ms, input_delay, old_step, old_delay);
                        }
                    }
                    if (local_paths_crc != 0 && h->paths_crc32 != 0 && h->paths_crc32 != local_paths_crc) {
                        wf |= WARN_MODS_MISMATCH;
                        printf("[NET] WARNING: Installed mods/DLCs differ (local paths CRC=0x%08X vs peer=0x%08X)!\n",
                               local_paths_crc, h->paths_crc32);
                        LOG_WARN("MOD/DLC MISMATCH: local paths.cfgpack CRC=0x%08X vs peer=0x%08X",
                                 local_paths_crc, h->paths_crc32);
                    }
                }
                if (len >= sizeof(HelloPayload)) {
                    // Compare simulation-critical user_opts.cfgpack settings and auto-sync Client -> Host!
                    std::string diffs;
                    int diff_cnt = 0;
                    for (size_t k = 0; k < SIM_OPT_COUNT; ++k) {
                        bool lv = (local_sim_opts.valid_mask & (1u << k)) != 0;
                        bool rv = (h->sim_opts.valid_mask & (1u << k)) != 0;
                        if (lv && rv && local_sim_opts.values[k] != h->sim_opts.values[k]) {
                            diff_cnt++;
                            if (!diffs.empty()) diffs += ", ";
                            diffs += std::string(kSimOptNames[k]) + "(local=" +
                                     std::to_string(local_sim_opts.values[k]) + " vs peer=" +
                                     std::to_string(h->sim_opts.values[k]) + ")";
                        }
                    }
                    if (diff_cnt > 0) {
                        LOG_WARN("SIM OPTS DIFF (%d): %s", diff_cnt, diffs.c_str());
                        printf("[NET] Sim options differ (%d): %s\n", diff_cnt, diffs.c_str());
                    } else {
                        LOG_INFO("Sim options match peer (%s)", format_sim_opts(h->sim_opts).c_str());
                    }
                    if (!is_host && h->role == 0 && h->sim_opts.valid_mask != 0) {
                        host_sim_opts = h->sim_opts;
                        has_host_sim_opts = true;
                        char dst_path[128];
                        snprintf(dst_path, sizeof(dst_path), "gtmf_coop\\coop_user_opts_slot%d.cfgpack", slot);
                        int patched = 0, missing = 0;
                        if (write_patched_user_opts(local_user_opts_path, dst_path, host_sim_opts, patched, missing)) {
                            client_patched_opts_path = dst_path;
                            LOG_INFO("Prepared non-destructive Client sim-opts override '%s' (patched=%d, missing=%d)",
                                     dst_path, patched, missing);
                            if (missing > 0) wf |= WARN_SIM_OPTS_MISMATCH;
                        } else if (diff_cnt > 0) {
                            wf |= WARN_SIM_OPTS_MISMATCH;
                            LOG_WARN("Failed to write Client sim-opts override from '%s'", local_user_opts_path.c_str());
                        }
                        if (local_pipe_connected.load()) {
                            NetMsg om{MsgType::SimOptsSync, std::vector<uint8_t>(sizeof(SimOptsPayload))};
                            memcpy(om.payload.data(), &host_sim_opts, sizeof(SimOptsPayload));
                            pipe_outbox.push_back(std::move(om));
                        }
                        // If Client already finished loading tacgame BEFORE Hello arrived and options differed, warn!
                        if (local_battle_loaded.load() && diff_cnt > 0) {
                            wf |= WARN_SIM_OPTS_MISMATCH;
                            LOG_WARN("Client already loaded tacgame before Host sim-opts arrived; restart battle to apply");
                        }
                    }
                }
                if (len >= HELLO_PAYLOAD_V2_SIZE && (h->reserved & HELLO_FLAG_SESSION_ABORTED) != 0 && local_in_tac.load()) {
                    battle_session_aborted = true;
                    lockstep_running = false;
                    LOG_WARN("Peer reported previous battle aborted by disconnect -> marking local session aborted cleanly");
                }
                if (battle_session_aborted) {
                    wf |= WARN_PEER_DROPPED_MID_BATTLE;
                }
                warn_flags.store(wf);
                peer_hello_received.store(true);
                printf("[NET] Peer HELLO from '%s' (role=%s, ver=%u, step=%ums, delay=%u)\n",
                       peer_name.c_str(), h->role == 0 ? "HOST" : "CLIENT", h->version, step_ms, input_delay);
                LOG_INFO("Peer HELLO from '%s' (role=%s, ver=%u, step=%ums, delay=%u, warn=0x%02X)",
                         peer_name.c_str(), h->role == 0 ? "HOST" : "CLIENT", h->version, step_ms, input_delay, wf);
                if (!lockstep_running && local_battle_loaded.load() && peer_battle_loaded.load()) {
                    reset_lockstep_session_locked();
                }
            }
            push_status_to_mod();
            break;
        }
        case MsgType::PreBattleSync: {
            if (len < PREBATTLE_PEER_V14_SIZE) break; // older versions send no mod contents
            PreBattlePeerInfo incoming{};
            memcpy(&incoming, data, (std::min)(len, sizeof(incoming)));
            {
                std::lock_guard<std::mutex> lk(mtx);
                bool settings_changed = !peer_prebattle_received ||
                    peer_prebattle.version != incoming.version ||
                    peer_prebattle.mods_crc32 != incoming.mods_crc32 ||
                    (peer_prebattle.content.ready && peer_prebattle.content.total != incoming.content.total) ||
                    memcmp(&peer_prebattle.sim_opts, &incoming.sim_opts, sizeof(SimOptsPayload)) != 0;
                peer_prebattle = incoming;
                peer_prebattle_received = true;
                if (settings_changed) {
                    // Any settings change on peer invalidates stale local agreement until reviewed!
                    local_pb_agreed = false;
                }
                if (!is_host && incoming.role == 0 && incoming.sim_opts.valid_mask != 0) {
                    host_sim_opts = incoming.sim_opts;
                    has_host_sim_opts = true;
                    if (local_pipe_connected.load()) {
                        NetMsg om{MsgType::SimOptsSync, std::vector<uint8_t>(sizeof(SimOptsPayload))};
                        memcpy(om.payload.data(), &host_sim_opts, sizeof(SimOptsPayload));
                        pipe_outbox.push_back(std::move(om));
                    }
                }
                auto st = build_prebattle_state_locked();
                if (st.all_green) {
                    pb_review_requested = false;
                }
                update_warn_flags_from_prebattle_locked();
                LOG_INFO("Received PreBattleSync from peer (ver=%u, mods='%s', diffs=%u, green=%u, peer_agreed=%u)",
                         incoming.version, incoming.mods_summary, st.sim_diff_count, st.all_green, incoming.agreed);
                if (st.mods_diff[0]) LOG_WARN("MOD MISMATCH: %s", st.mods_diff);
                push_prebattle_state_locked();
            }
            push_status_to_mod();
            break;
        }
        case MsgType::PreBattleAction: {
            if (len < sizeof(PreBattleActionPayload)) break;
            const auto* act = reinterpret_cast<const PreBattleActionPayload*>(data);
            if (act->action == PB_ACT_REQUEST_REVIEW) {
                std::lock_guard<std::mutex> lk(mtx);
                pb_review_requested = true;
                LOG_INFO("Peer requested Pre-Battle settings review -> opening comparison UI");
                push_prebattle_state_locked();
            }
            break;
        }
        case MsgType::Ping: {
            queue_peer(MsgType::Pong, data, len);
            break;
        }
        case MsgType::Pong: {
            if (len >= 8) {
                uint64_t ts = 0;
                memcpy(&ts, data, 8);
                uint64_t now = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (now >= ts) rtt_ms.store(static_cast<uint32_t>((now - ts) / 1000));
            }
            break;
        }
        case MsgType::ProcessAttached: {
            if (len < sizeof(ProcessAttachedPayload)) break;
            const auto* p = reinterpret_cast<const ProcessAttachedPayload*>(data);
            peer_in_tac.store(p->is_tacgame != 0);
            peer_battle_loaded.store(false);
            printf("[NET] Peer switched to %s\n", p->is_tacgame ? "TACGAME" : "OPGAME");
            LOG_INFO("Peer switched to %s", p->is_tacgame ? "TACGAME" : "OPGAME");
            {
                std::lock_guard<std::mutex> lk(mtx);
                reset_lockstep_session_locked();
                if (is_host && p->is_tacgame && synced_battle_seed != 0) {
                    NetMsg sm{MsgType::BattleSeedSync, std::vector<uint8_t>(4), {}};
                    memcpy(sm.payload.data(), &synced_battle_seed, 4);
                    queue_peer_locked(std::move(sm));
                    LOG_INFO("Re-sent cached Host battle_seed=0x%08X to Client on TACGAME attach", synced_battle_seed);
                }
            }
            push_status_to_mod();
            break;
        }
        case MsgType::BattleLoaded: {
            peer_battle_loaded.store(true);
            printf("[NET] Peer battle loaded (Frame 1 ready)!\n");
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (!lockstep_running) reset_lockstep_session_locked();
            }
            push_status_to_mod();
            break;
        }
        case MsgType::TurnDone: {
            if (len < sizeof(TurnDonePayload)) break;
            const auto* td = reinterpret_cast<const TurnDonePayload*>(data);
            std::lock_guard<std::mutex> lk(mtx);
            remote_hashes[td->turn_id] = td->dt1_hash;
            check_hash_locked(td->turn_id);
            break;
        }
        case MsgType::LocalControlReq: {
            if (is_host && len >= sizeof(LocalControlPayload)) {
                const auto* c = reinterpret_cast<const LocalControlPayload*>(data);
                std::lock_guard<std::mutex> lk(mtx);
                if (c->kind == 1) desired_paused = !desired_paused;
                else if (c->kind == 2 && c->speed_x100 > 0) desired_speed = c->speed_x100;
                else if (c->kind == 3 && !battle_started) {
                    client_deploy_ready = !client_deploy_ready;
                    printf("[DEPLOY] Client ready=%d (Host ready=%d)\n",
                           client_deploy_ready ? 1 : 0, host_deploy_ready ? 1 : 0);
                    if (host_deploy_ready && client_deploy_ready) {
                        battle_started = true;
                        printf("[DEPLOY] Both players READY -> starting battle synchronously!\n");
                        pipe_outbox.push_back({MsgType::StartBattleGo, {}});
                    }
                    broadcast_deploy_flags_locked();
                    break;
                }
                printf("[CTRL] Client requested control kind=%u -> paused=%d speed=%.2fx\n",
                       c->kind, desired_paused ? 1 : 0, desired_speed / 100.0f);
            }
            break;
        }
        case MsgType::DeployReady: {
            if (!is_host && len >= 1) {
                uint8_t flags = data[0];
                std::lock_guard<std::mutex> lk(mtx);
                host_deploy_ready = (flags & 1u) != 0;
                client_deploy_ready = (flags & 2u) != 0;
                battle_started = (flags & 4u) != 0;
                pipe_outbox.push_back({MsgType::DeployReady, {flags}});
            }
            break;
        }
        case MsgType::TurnInput: {
            if (len < sizeof(TurnHeader)) break;
            const auto* hdr = reinterpret_cast<const TurnHeader*>(data);
            std::vector<std::vector<uint8_t>> evs;
            size_t pos = sizeof(TurnHeader);
            for (uint32_t i = 0; i < hdr->event_count && pos + 4 <= len; ++i) {
                uint32_t n = 0;
                memcpy(&n, data + pos, 4); pos += 4;
                if (pos + n > len) break;
                evs.emplace_back(data + pos, data + pos + n);
                pos += n;
            }
            std::lock_guard<std::mutex> lk(mtx);
            TurnBundle& b = turns[hdr->turn_id];
            if (is_host) {
                b.has_client = true;
                b.client_prev_hash = hdr->prev_turn_hash;
                b.client_events = std::move(evs);
            } else {
                b.has_host = true;
                b.paused = hdr->paused;
                b.speed_x100 = hdr->speed_x100;
                b.host_prev_hash = hdr->prev_turn_hash;
                b.host_events = std::move(evs);
            }
            try_commit_turns_locked();
            break;
        }
        case MsgType::TacImageBegin: {
            if (len < sizeof(TacImageBeginPayload)) break;
            const auto* beg = reinterpret_cast<const TacImageBeginPayload*>(data);
            {
                std::lock_guard<std::mutex> lk(mtx);
                tac_expected_size = beg->total_size;
                tac_expected_crc  = beg->crc32;
                tac_recv_buf.assign(beg->total_size, 0);
                if (beg->battle_seed) synced_battle_seed = beg->battle_seed;
            }
            printf("[HANDOFF] Receiving Host battle package (%u bytes, CRC 0x%08X)...\n",
                   beg->total_size, beg->crc32);
            break;
        }
        case MsgType::TacImageChunk: {
            if (len < 4) break;
            uint32_t off = 0;
            memcpy(&off, data, 4);
            size_t chunk_len = len - 4;
            std::lock_guard<std::mutex> lk(mtx);
            if (off + chunk_len <= tac_recv_buf.size()) {
                memcpy(tac_recv_buf.data() + off, data + 4, chunk_len);
            }
            break;
        }
        case MsgType::TacImageEnd: {
            if (!is_host) {
                handle_client_tac_image_end();
            }
            break;
        }
        case MsgType::BattleSeedSync: {
            if (len >= 4) {
                std::lock_guard<std::mutex> lk(mtx);
                memcpy(&synced_battle_seed, data, 4);
            }
            queue_pipe(type, data, len);
            break;
        }
        case MsgType::PeerPresence:
        case MsgType::TacticalPing:
        case MsgType::PlatoonClaim:
        case MsgType::PeerOrderFlash:
        case MsgType::DiagEnv:
        case MsgType::DiagDigest:
        case MsgType::DiagSnapshot: {
            queue_pipe(type, data, len);
            break;
        }
        default:
            break;
        }
    }

    static bool sock_send_all(SOCKET s, const void* buf, size_t len) {
        const char* p = static_cast<const char*>(buf);
        size_t sent = 0;
        while (sent < len) {
            int n = send(s, p + sent, static_cast<int>(len - sent), 0);
            if (n <= 0) return false;
            sent += n;
        }
        return true;
    }

    static bool sock_recv_all(SOCKET s, void* buf, size_t len) {
        char* p = static_cast<char*>(buf);
        size_t got = 0;
        while (got < len) {
            int n = recv(s, p + got, static_cast<int>(len - got), 0);
            if (n <= 0) return false;
            got += n;
        }
        return true;
    }

    void run_peer_session(SOCKET s) {
        BOOL nodelay = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        BOOL keepalive = TRUE;
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));
        uint32_t hello_flags = 0;
        {
            std::lock_guard<std::mutex> lk(mtx);
            peer_sock = s;
            if (battle_session_aborted) hello_flags |= HELLO_FLAG_SESSION_ABORTED;
        }

        last_peer_rx_ms.store(GetTickCount64());
        peer_connected.store(true);
        peer_hello_received.store(false);
        warn_flags.store((hello_flags & HELLO_FLAG_SESSION_ABORTED) ? WARN_PEER_DROPPED_MID_BATTLE : 0);
        printf("[NET] Peer TCP connected!\n");
        LOG_INFO("Peer TCP connected");

        HelloPayload hp{};
        hp.version = PROTOCOL_VERSION;
        hp.role = is_host ? 0 : 1;
        hp.slot = static_cast<uint8_t>(slot);
        strncpy_s(hp.name, player_name.c_str(), _TRUNCATE);
        hp.step_ms = step_ms;
        hp.input_delay = input_delay;
        hp.paths_crc32 = local_paths_crc;
        hp.reserved = hello_flags;
        // Refresh local mods & user_opts right before handshake so recent Options edits are picked up!
        {
            std::lock_guard<std::mutex> lk(mtx);
            refresh_local_prebattle_locked();
            local_pb_agreed = false;
            peer_prebattle_received = false;
            pb_review_requested = false;
            hp.paths_crc32 = local_paths_crc;
            hp.sim_opts = local_sim_opts;
            queue_peer_locked({MsgType::Hello, std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&hp), reinterpret_cast<uint8_t*>(&hp) + sizeof(hp)), {}});
            send_prebattle_sync_to_peer_locked();
            push_prebattle_state_locked();
        }

        if (local_pipe_connected.load()) {
            ProcessAttachedPayload ap{GetCurrentProcessId(), static_cast<uint8_t>(local_in_tac.load() ? 1 : 0), {}};
            queue_peer(MsgType::ProcessAttached, &ap, sizeof(ap));
            if (local_battle_loaded.load()) {
                queue_peer(MsgType::BattleLoaded, nullptr, 0);
            }
        }
        push_status_to_mod();

        std::atomic<bool> session_alive{true};
        std::thread writer([&]() {
            while (running.load() && session_alive.load()) {
                NetMsg out;
                bool has = false;
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (!peer_outbox.empty()) {
                        auto& front = peer_outbox.front();
                        if (sim_rtt_ms == 0 || std::chrono::steady_clock::now() >= front.send_at) {
                            out = std::move(front);
                            peer_outbox.pop_front();
                            has = true;
                        }
                    }
                }
                if (!has) { Sleep(1); continue; }
                PacketHeader hdr{MAGIC, static_cast<uint16_t>(out.type), 0, static_cast<uint32_t>(out.payload.size())};
                if (!sock_send_all(s, &hdr, sizeof(hdr)) ||
                    (!out.payload.empty() && !sock_send_all(s, out.payload.data(), out.payload.size()))) {
                    session_alive.store(false);
                    break;
                }
            }
        });

        while (running.load() && session_alive.load()) {
            PacketHeader hdr{};
            if (!sock_recv_all(s, &hdr, sizeof(hdr))) break;
            last_peer_rx_ms.store(GetTickCount64());
            if (hdr.magic != MAGIC || hdr.payload_size > 16 * 1024 * 1024) break;
            std::vector<uint8_t> body(hdr.payload_size);
            if (hdr.payload_size > 0 && !sock_recv_all(s, body.data(), body.size())) break;
            last_peer_rx_ms.store(GetTickCount64());
            handle_peer_msg(static_cast<MsgType>(hdr.type), body.data(), body.size());
        }

        session_alive.store(false);
        SOCKET to_close = INVALID_SOCKET;
        {
            std::lock_guard<std::mutex> lk(mtx);
            if (peer_sock == s) {
                to_close = peer_sock;
                peer_sock = INVALID_SOCKET;
            }
        }
        if (to_close != INVALID_SOCKET) {
            shutdown(to_close, SD_BOTH);
            closesocket(to_close);
        }
        if (writer.joinable()) writer.join();

        peer_connected.store(false);
        peer_hello_received.store(false);
        peer_in_tac.store(false);
        peer_battle_loaded.store(false);
        {
            std::lock_guard<std::mutex> lk(mtx);
            peer_prebattle_received = false;
            local_pb_agreed = false;
            pb_review_requested = false;
            bool dropped_mid_battle = lockstep_running && (battle_started || next_commit_turn > input_delay + 4);
            lockstep_running = false;
            peer_outbox.clear();
            staged_placement_sub1.clear();
            if (dropped_mid_battle || battle_session_aborted) {
                battle_session_aborted = true;
                warn_flags.store(WARN_PEER_DROPPED_MID_BATTLE);
                if (dropped_mid_battle) {
                    LOG_WARN("Peer disconnected mid-battle (turn=%u, battle_started=%d) -> returning local game cleanly to SP",
                             next_commit_turn, battle_started ? 1 : 0);
                } else {
                    LOG_WARN("Peer disconnected again after SP fallback -> preserving WARN_PEER_DROPPED_MID_BATTLE latch");
                }
            } else {
                warn_flags.store(0);
            }
            push_prebattle_state_locked();
        }
        printf("[NET] Peer disconnected.\n");
        LOG_INFO("Peer disconnected");
        push_status_to_mod();
    }

    void tcp_loop() {
        while (running.load()) {
            if (is_host) {
                SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                BOOL reuse = TRUE;
                setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = INADDR_ANY;
                addr.sin_port = htons(port);
                if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(ls, 1) != 0) {
                    printf("[NET] Failed to bind/listen on port %u (err=%d)\n", port, WSAGetLastError());
                    closesocket(ls);
                    Sleep(2000);
                    continue;
                }
                printf("[HOST] Listening on TCP 0.0.0.0:%u (slot %d)...\n", port, slot);
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    listen_sock = ls;
                }
                SOCKET cs = accept(ls, nullptr, nullptr);
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (listen_sock == ls) {
                        listen_sock = INVALID_SOCKET;
                        closesocket(ls);
                    }
                }
                if (cs != INVALID_SOCKET) {
                    if (running.load()) {
                        run_peer_session(cs);
                    } else {
                        closesocket(cs);
                    }
                }
            } else {
                SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_port = htons(port);
                inet_pton(AF_INET, host_ip.c_str(), &addr.sin_addr);
                printf("[CLIENT] Connecting to %s:%u (slot %d)...\n", host_ip.c_str(), port, slot);
                if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                    run_peer_session(s);
                } else {
                    closesocket(s);
                    Sleep(1500);
                }
            }
        }
    }

    static bool pipe_write_all(HANDLE h, const void* buf, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(buf);
        size_t sent = 0;
        while (sent < len) {
            DWORD w = 0;
            if (!WriteFile(h, p + sent, static_cast<DWORD>(len - sent), &w, nullptr) || w == 0) return false;
            sent += w;
        }
        return true;
    }

    static bool pipe_read_all(HANDLE h, void* buf, size_t len) {
        uint8_t* p = static_cast<uint8_t*>(buf);
        size_t got = 0;
        while (got < len) {
            DWORD r = 0;
            if (!ReadFile(h, p + got, static_cast<DWORD>(len - got), &r, nullptr) || r == 0) return false;
            got += r;
        }
        return true;
    }

    void pipe_loop() {
        char pipe_name[128];
        snprintf(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\gtmf_coop_%d", slot);
        printf("[IPC] Serving local game pipe %s\n", pipe_name);

        while (running.load()) {
            HANDLE h = CreateNamedPipeA(
                pipe_name, PIPE_ACCESS_DUPLEX,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1, 1024 * 1024, 1024 * 1024, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) { Sleep(500); continue; }

            BOOL ok = ConnectNamedPipe(h, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (!ok) { CloseHandle(h); continue; }

            local_pipe_connected.store(true);
            push_status_to_mod();

            bool alive = true;
            while (running.load() && alive) {
                for (;;) {
                    NetMsg out;
                    {
                        std::lock_guard<std::mutex> lk(mtx);
                        if (pipe_outbox.empty()) break;
                        out = std::move(pipe_outbox.front());
                        pipe_outbox.pop_front();
                    }
                    PacketHeader hdr{MAGIC, static_cast<uint16_t>(out.type), 0, static_cast<uint32_t>(out.payload.size())};
                    if (!pipe_write_all(h, &hdr, sizeof(hdr)) ||
                        (!out.payload.empty() && !pipe_write_all(h, out.payload.data(), out.payload.size()))) {
                        alive = false;
                        break;
                    }
                }
                if (!alive) break;

                bool read_any = false;
                for (int burst = 0; burst < 16 && alive; ++burst) {
                    DWORD avail = 0;
                    if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) { alive = false; break; }
                    if (avail < sizeof(PacketHeader)) break;
                    PacketHeader hdr{};
                    if (!pipe_read_all(h, &hdr, sizeof(hdr))) { alive = false; break; }
                    if (hdr.magic != MAGIC || hdr.payload_size > 16 * 1024 * 1024) { alive = false; break; }
                    std::vector<uint8_t> body(hdr.payload_size);
                    if (hdr.payload_size > 0 && !pipe_read_all(h, body.data(), body.size())) { alive = false; break; }
                    handle_mod_msg(static_cast<MsgType>(hdr.type), body.data(), body.size());
                    read_any = true;
                }
                if (!read_any && alive) {
                    Sleep(1);
                }
            }

            local_pipe_connected.store(false);
            DisconnectNamedPipe(h);
            CloseHandle(h);
            printf("[IPC] Game process detached (normal during opgame <-> tacgame switch).\n");
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    Bridge b;
    // Load defaults from gtmf_coop.ini (CLI flags always override INI values)
    {
        const char* ini = ".\\gtmf_coop.ini";
        char buf[128] = {};
        if (GetPrivateProfileStringA("coop", "host_ip", "", buf, sizeof(buf), ini) > 0) b.host_ip = buf;
        if (GetPrivateProfileStringA("coop", "player_name", "", buf, sizeof(buf), ini) > 0) b.player_name = buf;
        if (GetPrivateProfileStringA("coop", "winpos", "", buf, sizeof(buf), ini) > 0) b.client_winpos = buf;
        int p = GetPrivateProfileIntA("coop", "port", 0, ini);
        if (p > 0 && p <= 65535) b.port = static_cast<uint16_t>(p);
        int st = GetPrivateProfileIntA("coop", "step_ms", 0, ini);
        if (st >= 20 && st <= 200) b.step_ms = static_cast<uint32_t>(st);
        int dl = GetPrivateProfileIntA("coop", "input_delay", 0, ini);
        if (dl >= 1 && dl <= 20) b.input_delay = static_cast<uint32_t>(dl);
        int sl = GetPrivateProfileIntA("coop", "slot", -1, ini);
        if (sl >= 0 && sl <= 7) b.slot = sl;
    }
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--host") b.is_host = true;
        else if (a == "--join" && i + 1 < argc) { b.is_host = false; b.host_ip = argv[++i]; }
        else if (a == "--port" && i + 1 < argc) b.port = static_cast<uint16_t>(atoi(argv[++i]));
        else if (a == "--slot" && i + 1 < argc) b.slot = atoi(argv[++i]);
        else if (a == "--name" && i + 1 < argc) b.player_name = argv[++i];
        else if (a == "--step" && i + 1 < argc) b.step_ms = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--delay" && i + 1 < argc) b.input_delay = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--auto-start-turn" && i + 1 < argc) b.auto_start_turn = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--sim-rtt-ms" && i + 1 < argc) b.sim_rtt_ms = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--winpos" && i + 1 < argc) b.client_winpos = argv[++i];
        else if (a == "--no-auto-launch") b.auto_launch_tac = false;
        else if (a == "--auto-exit") b.auto_exit_when_no_game = true;
        else if (a == "--auto-exit-ms" && i + 1 < argc) {
            b.auto_exit_when_no_game = true;
            int ms = atoi(argv[++i]);
            if (ms >= 500 && ms <= 60000) b.auto_exit_grace_ms = static_cast<uint32_t>(ms);
        }
        else if (a == "--watch-exe" && i + 1 < argc) b.watch_exe = argv[++i];
    }
    if (b.player_name == "Player" || b.player_name.empty()) b.player_name = b.is_host ? "Host" : "Client";

    gtmf::log::init("bridge", b.slot);
    b.local_user_opts_path = Bridge::resolve_user_opts_path();
    // Crash-proof startup recovery: if a previous Co-op session crashed leaving .coop_backup behind, restore it!
    if (b.slot == 0 && !Bridge::is_process_running("starter_x64.exe")) {
        b.restore_user_opts_backup_if_present("crash recovery on startup");
    }
    Bridge::read_mods_from_paths_cfgpack("data\\paths.cfgpack", b.local_mods_summary, b.local_paths_crc, b.local_addons);
    b.local_sim_opts = Bridge::read_sim_opts_from_cfgpack(b.local_user_opts_path);
    LOG_INFO("Bridge started (role=%s, slot=%d, port=%u, step=%u, delay=%u, mods='%s' (0x%08X), auto_exit=%d, grace=%ums)",
             b.is_host ? "HOST" : "CLIENT", b.slot, b.port, b.step_ms, b.input_delay,
             b.local_mods_summary.c_str(), b.local_paths_crc,
             b.auto_exit_when_no_game ? 1 : 0, b.auto_exit_grace_ms);
    LOG_INFO("Local sim opts from '%s': %s", b.local_user_opts_path.c_str(), Bridge::format_sim_opts(b.local_sim_opts).c_str());
    printf("=============================================================\n");
    printf("  GTMF Co-op Bridge (%s) | Slot %d | Port %u | Step %ums | Delay %u%s\n",
           b.is_host ? "HOST" : ("CLIENT -> " + b.host_ip).c_str(),
           b.slot, b.port, b.step_ms, b.input_delay,
           b.sim_rtt_ms ? (" | SimRTT " + std::to_string(b.sim_rtt_ms) + "ms").c_str() : "");
    printf("  Commands: status | launch | ready | start | pause | speed <50|100|200> | quit\n");
    printf("=============================================================\n");

    std::thread t_tcp(&Bridge::tcp_loop, &b);
    std::thread t_pipe(&Bridge::pipe_loop, &b);
    std::thread t_pace(&Bridge::lockstep_pacing_loop, &b);
    std::thread t_content(&Bridge::content_loop, &b);
    std::thread t_watch;
    if (b.auto_exit_when_no_game) {
        t_watch = std::thread(&Bridge::watchdog_loop, &b);
    }

    std::thread t_stdin([&b]() {
        std::string line;
        while (b.running.load()) {
            if (!std::getline(std::cin, line)) {
                // Non-interactive / redirected / detached stdin: stop reading console commands
                break;
            }
            if (!b.running.load()) break;
            if (line == "quit" || line == "exit") {
                b.request_shutdown("console quit");
                break;
            } else if (line == "status") {
                std::lock_guard<std::mutex> lk(b.mtx);
                printf("[STATUS] pipe=%d peer=%d local_tac=%d peer_tac=%d lockstep=%d turn=%u rtt=%ums paused=%d spd=%.1fx\n",
                       b.local_pipe_connected.load(), b.peer_connected.load(),
                       b.local_in_tac.load(), b.peer_in_tac.load(),
                       b.lockstep_running ? 1 : 0, b.next_commit_turn, b.rtt_ms.load(),
                       b.desired_paused ? 1 : 0, b.desired_speed / 100.0f);
            } else if (line == "launch" && b.is_host) {
                // Host convenience command: stream current tacgame_image.cfgpack to Client and launch both!
                std::ifstream f("data\\common\\shared\\config\\tacgame_image.cfgpack", std::ios::binary | std::ios::ate);
                if (!f) {
                    printf("[HOST] Could not open data\\common\\shared\\config\\tacgame_image.cfgpack\n");
                } else {
                    auto sz = static_cast<size_t>(f.tellg());
                    f.seekg(0);
                    std::vector<uint8_t> buf(sz);
                    f.read(reinterpret_cast<char*>(buf.data()), sz);
                    TacImageBeginPayload beg{static_cast<uint32_t>(sz), crc32_compute(buf.data(), buf.size()), 0};
                    printf("[HOST] Streaming tacgame_image.cfgpack (%zu bytes, CRC 0x%08X) to Client...\n", sz, beg.crc32);
                    b.queue_peer(MsgType::TacImageBegin, &beg, sizeof(beg));
                    constexpr size_t CHUNK = 32768;
                    for (size_t off = 0; off < sz; off += CHUNK) {
                        size_t n = (sz - off < CHUNK) ? (sz - off) : CHUNK;
                        std::vector<uint8_t> pkt(4 + n);
                        uint32_t off32 = static_cast<uint32_t>(off);
                        memcpy(pkt.data(), &off32, 4);
                        memcpy(pkt.data() + 4, buf.data() + off, n);
                        b.queue_peer(MsgType::TacImageChunk, pkt.data(), pkt.size());
                    }
                    b.queue_peer(MsgType::TacImageEnd, nullptr, 0);
                    b.launch_client_tacgame_async();
                }
            } else if (line == "start" && b.is_host) {
                printf("[HOST] Triggering synchronized End Placement + Start Battle...\n");
                {
                    std::lock_guard<std::mutex> lk(b.mtx);
                    b.host_deploy_ready = true;
                    b.client_deploy_ready = true;
                    b.battle_started = true;
                    b.broadcast_deploy_flags_locked();
                }
                b.queue_pipe(MsgType::StartBattleGo, nullptr, 0);
            } else if (line == "ready") {
                LocalControlPayload c{3, 0, 0};
                b.handle_mod_msg(MsgType::LocalControlReq, reinterpret_cast<uint8_t*>(&c), sizeof(c));
            } else if (line == "pause") {
                LocalControlPayload c{1, 0, 0};
                b.handle_mod_msg(MsgType::LocalControlReq, reinterpret_cast<uint8_t*>(&c), sizeof(c));
            } else if (line.rfind("speed ", 0) == 0) {
                uint16_t sp = static_cast<uint16_t>(atoi(line.c_str() + 6));
                LocalControlPayload c{2, 0, sp};
                b.handle_mod_msg(MsgType::LocalControlReq, reinterpret_cast<uint8_t*>(&c), sizeof(c));
            }
        }
    });

    while (b.running.load()) {
        Sleep(100);
    }

    b.request_shutdown("main loop ended");
    Sleep(50);
    t_stdin.detach();
    t_tcp.detach();
    t_pipe.detach();
    if (t_content.joinable()) t_content.join();
    t_pace.detach();
    if (t_watch.joinable()) t_watch.detach();
    gtmf::log::shutdown();
    WSACleanup();
    ExitProcess(0);
}
