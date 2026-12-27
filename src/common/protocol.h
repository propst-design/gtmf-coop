#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace gtmf::proto {

constexpr uint32_t MAGIC = 0x47544D50; // "GTMP"
constexpr uint16_t PROTOCOL_VERSION = 16; // 16: battles run in the engine's deterministic mode
constexpr uint16_t DEFAULT_PORT = 27055;

// Lockstep defaults: 50 ms sim step (20 Hz), 4-turn input delay (200 ms, WAN-ready)
constexpr uint32_t DEFAULT_STEP_MS = 50;
constexpr uint32_t DEFAULT_INPUT_DELAY_TURNS = 4;

enum class MsgType : uint16_t {
    // Session / Bridge <-> Peer & Mod <-> Bridge
    Hello               = 1,   // role, protocol version, player name
    HelloAck            = 2,   // assigned player_id, host/client status
    PeerStatus          = 3,   // bridge -> mod: connected, peer_name, rtt_ms, role, process_mode
    Ping                = 4,   // timestamp_us
    Pong                = 5,   // echo timestamp_us

    // Battle handoff (opgame -> tacgame)
    TacImageBegin       = 10,  // total_size, crc32, battle_seed
    TacImageChunk       = 11,  // offset, raw bytes
    TacImageEnd         = 12,  // launch_cmd / trigger client launch
    ProcessAttached     = 13,  // mod -> bridge: pid, is_tacgame (0=opgame, 1=tacgame)
    BattleSeedSync      = 14,  // host -> client: uint32_t battle_seed
    BattleLoaded        = 15,  // mod -> bridge -> peer: Frame-1 i_intereff ready (map load done!)
    SimOptsSync         = 16,  // bridge -> client mod: Host's authoritative SimOptsPayload (user_opts.cfgpack sim keys)

    // Deployment & Phase Sync
    DeployReady         = 20,  // player_id, ready_bool
    PlacementBlob       = 21,  // raw DT3d event_kind=2 payload (tacplc_image + RNG generators)
    StartBattleGo       = 22,  // bridge -> host mod: trigger synchronized EndPlacement / StartBattle

    // Real-time Lockstep Combat
    LocalOrderCaptured  = 30,  // mod -> bridge: raw DT3 event_kind=1 payload from adv_interf!0x14520
    LocalControlReq     = 31,  // mod -> bridge: pause_toggle / speed_change / phase_req
    TurnInput           = 32,  // peer <-> peer: turn_id, player_id, prev_hash, pause_state, speed_x100, order_count, orders[]
    TurnCommit          = 33,  // bridge -> mod: canonical committed Turn N packet (host orders + client orders + tick params)
    TurnDone            = 34,  // mod -> bridge: turn_id, computed_dt1_hash, sim_time_ms

    // Diagnostics / Desync / Chat / Diegetic Co-op Markers (out-of-band, non-lockstep)
    DesyncAlert         = 40,  // turn_id, host_hash, client_hash
    ChatMessage         = 41,  // player_id, utf8 text
    PeerPresence        = 42,  // camera look-at, map_open, selected unit handles
    TacticalPing        = 43,  // world-space tactical ping (MOVE / ENEMY / DEFEND)
    PlatoonClaim        = 44,  // soft platoon assignment tag (0=shared, 1=host, 2=client)
    PeerOrderFlash      = 45,  // brief highlight on units just ordered by peer
    ShutdownBridge      = 46,  // mod -> bridge: cleanly stop co-op session from in-game menu

    // Pre-Battle Settings Comparison, Bidirectional Sync & Mutual Agreement (Protocol v5)
    PreBattleSync       = 50,  // peer <-> peer: PreBattlePeerInfo (version, user mods, sim opts, agreed)
    PreBattleState      = 51,  // bridge -> mod: full side-by-side Host vs Client PreBattleStatePayload
    PreBattleAction     = 52,  // mod -> bridge (and peer <-> peer): PreBattleActionPayload

    // Desync diagnostics (mod <-> mod, relayed verbatim by both bridges; payloads in common/diag.h).
    // Out-of-band and ignored by older peers, so no PROTOCOL_VERSION bump is needed.
    DiagEnv             = 60,  // diag::EnvInfo (CPU, game build, maths results, plugins)
    DiagDigest          = 61,  // diag::Digest per executed turn
    DiagSnapshot        = 62,  // diag::SnapshotHeader + Entry[] for a turn whose digests differ
};

#pragma pack(push, 1)
struct PacketHeader {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;
    uint32_t payload_size;
};

constexpr size_t HELLO_PAYLOAD_V1_SIZE = 36;
constexpr size_t HELLO_PAYLOAD_V2_SIZE = 52;

constexpr size_t SIM_OPT_COUNT = 19;
inline constexpr const char* kSimOptNames[SIM_OPT_COUNT] = {
    "ai_level",
    "ai_full_info",
    "ai_ambush",
    "phys_far50",
    "order_adv",
    "user_com_lev_spd",
    "fire_wave",
    "pop_turret",
    "chas_qual",
    "blood",
    "ext_horizont",
    "long_dust",
    "land_det",
    "flora_trim",
    "grass_trim",
    "ext_parts",
    "trim_parts",
    "adv_snd_phys",
    "show_enemy", // decides how long a spotted enemy stays "on screen", which gates soldiers' random draws
};
inline constexpr const char* kSimOptBlocks[SIM_OPT_COUNT] = {
    "i_aicolonel:aicolonel",
    "i_aicolonel:aicolonel",
    "i_aicolonel:aicolonel",
    "i_env:env",
    "i_divisions:divisions",
    "i_divisions:divisions",
    "i_fireman:fireman",
    "i_env:env",
    "i_pileff:pileff",
    "i_sre_resolver:sre_resolver",
    "i_env:env",
    "i_env:env",
    "i_orender:orender",
    "i_plantman:plantman",
    "i_grasseff:grasseff",
    "i_partsys:partsys",
    "i_partsys:partsys",
    "i_shellphys:shellphys",
    "i_visman:visman",
};
inline constexpr char kSimOptTypes[SIM_OPT_COUNT] = {
    'u', 'u', 'u', 'b', 'b', 'u', 'u', 'b', 'u', 'b',
    'u', 'b', 'u', 'f', 'f', 'b', 'u', 'b', 'b',
};
inline constexpr const char* kSimOptLabels[SIM_OPT_COUNT] = {
    "AI LEVEL",
    "AI FULL INFO",
    "AI AMBUSH",
    "FAR PHYSICS 50%",
    "ADVANCED ORDERS",
    "COMMAND SPEED",
    "FIRE WAVE",
    "POP-OFF TURRETS",
    "TRACK QUALITY",
    "BLOOD & GORE",
    "HORIZON RANGE",
    "LONG DUST",
    "TERRAIN DETAIL",
    "FLORA TRIM",
    "GRASS TRIM",
    "EXTRA PARTICLES",
    "TRIM PARTICLES",
    "ADV SOUND PHYS",
    "SHOW ENEMIES",
};

constexpr uint32_t HELLO_FLAG_SESSION_ABORTED = 1u << 0;

struct SimOptsPayload {
    uint32_t valid_mask;              // bit i = 1 if kSimOptNames[i] was found in user_opts.cfgpack
    uint32_t values[SIM_OPT_COUNT];   // raw u32 value from user_opts.cfgpack
};

struct HelloPayload {
    uint16_t version;
    uint8_t  role;       // 0 = Host, 1 = Client
    uint8_t  slot;       // 0 or 1 (for 1-PC multi-instance testing)
    char     name[32];
    // Protocol v2 extensions (Host authoritative lockstep params + mod parity check)
    uint32_t step_ms;
    uint32_t input_delay;
    uint32_t paths_crc32; // CRC32 of data\paths.cfgpack (detects missing mods/DLCs e.g. Tiger II)
    uint32_t reserved;
    // Protocol v3 extension (simulation-critical user_opts.cfgpack parity & auto-sync)
    SimOptsPayload sim_opts;
};

constexpr uint8_t WARN_VERSION_MISMATCH        = 1u << 0;
constexpr uint8_t WARN_MODS_MISMATCH           = 1u << 1;
constexpr uint8_t WARN_SIM_OPTS_MISMATCH       = 1u << 2;
constexpr uint8_t WARN_PEER_DROPPED_MID_BATTLE = 1u << 3;

struct PeerStatusPayload {
    uint8_t  role;           // 0 = Host, 1 = Client
    uint8_t  peer_connected; // 0 or 1
    uint8_t  peer_in_tac;    // 0 or 1
    uint8_t  deploy_flags;   // bit0=host_ready, bit1=client_ready, bit2=battle_started
    uint32_t rtt_ms;
    uint32_t step_ms;
    uint32_t input_delay;
    char     peer_name[32];
    uint8_t  warn_flags;     // WARN_* bitmask
    uint8_t  reserved[3];
};

struct ProcessAttachedPayload {
    uint32_t pid;
    uint8_t  is_tacgame;
    uint8_t  reserved[3];
};

struct LocalControlPayload {
    uint8_t  kind;       // 1 = pause toggle, 2 = set speed, 3 = deploy ready toggle, 4 = force sync
    uint8_t  value_u8;
    uint16_t speed_x100; // e.g. 50 = 0.5x, 100 = 1.0x, 200 = 2.0x
};

struct TurnHeader {
    uint32_t turn_id;
    uint32_t phys_ms;        // exact simulation step in ms (e.g. 50)
    float    visual_dt;      // exact visual_dt in seconds (e.g. 0.05f)
    uint32_t tick_flags;     // flags for ctrl_tick (usually 3 = first|last, +4 if paused)
    uint8_t  paused;
    uint8_t  reserved;
    uint16_t speed_x100;
    uint32_t prev_turn_hash; // DT1 PRNG hash from turn_id - 1
    uint32_t event_count;    // followed by event_count * { uint32_t len; uint8_t data[len]; }
};

struct TurnDonePayload {
    uint32_t turn_id;
    uint32_t dt1_hash;
    uint32_t sim_time_ms;
};

struct DesyncPayload {
    uint32_t turn_id;
    uint32_t host_hash;
    uint32_t client_hash;
};

struct TacImageBeginPayload {
    uint32_t total_size;
    uint32_t crc32;
    uint32_t battle_seed;
};

constexpr size_t MAX_SYNC_HANDLES = 16;

struct PeerPresencePayload {
    uint8_t  sender_role;       // 0 = Host, 1 = Client
    uint8_t  map_open;          // 1 if 2D tactical map is active
    uint8_t  selected_count;    // 0..MAX_SYNC_HANDLES
    uint8_t  reserved;
    float    cam_x, cam_y, cam_z;
    float    eye_x, eye_y, eye_z;
    uint32_t selected_handles[MAX_SYNC_HANDLES];
};

struct TacticalPingPayload {
    uint8_t  sender_role;       // 0 = Host, 1 = Client
    uint8_t  kind;              // 0 = MOVE, 1 = ENEMY, 2 = DEFEND
    uint16_t reserved;
    float    world_x, world_y, world_z;
};

struct PlatoonClaimPayload {
    uint32_t platoon_handle;    // unit_handle & 0x7FFFFE00u
    uint32_t rep_unit_handle;   // representative live unit handle in this platoon
    uint8_t  owner;             // 0 = Shared/Clear, 1 = Host, 2 = Client
    uint8_t  reserved[3];
};

struct PeerOrderFlashPayload {
    uint8_t  sender_role;
    uint8_t  count;             // 0..MAX_SYNC_HANDLES
    uint16_t reserved;
    uint32_t handles[MAX_SYNC_HANDLES];
};

enum PreBattleActionKind : uint8_t {
    PB_ACT_RESCAN         = 1,  // Re-read local user_opts.cfgpack & paths.cfgpack
    PB_ACT_ADOPT_PEER     = 2,  // Backup local user_opts.cfgpack and adopt peer's sim opts (both directions!)
    PB_ACT_RESTORE_BACKUP = 3,  // Restore local user_opts.cfgpack from .coop_backup
    PB_ACT_TOGGLE_AGREE   = 4,  // Toggle local mutual agreement flag
    PB_ACT_REQUEST_REVIEW = 5,  // Open PRE-BATTLE comparison tab on both Host and Client
    PB_ACT_CLEAR_REVIEW   = 6,  // Clear review_requested banner
};

// Protocol v15: what each mod contains, so equal names with different files and DLL mods are caught.
constexpr size_t MAX_MOD_PRINTS = 24;
struct ModPrint {
    char     name[43];
    uint8_t  dll;       // 1 = DLL mod, 0 = addon
    uint32_t hash;
};
struct ModContentPayload {
    uint8_t  ready;     // 0 while files are still being read
    uint8_t  count;
    uint8_t  reserved[2];
    uint32_t total;     // covers every mod, even past MAX_MOD_PRINTS
    ModPrint items[MAX_MOD_PRINTS];
};

enum ModsState : uint8_t { MODS_MATCH = 0, MODS_DIFFER = 1, MODS_CHECKING = 2 };

struct PreBattlePeerInfo {
    uint16_t       version;
    uint8_t        role;            // 0 = Host, 1 = Client
    uint8_t        agreed;          // 0 or 1
    uint32_t       mods_crc32;      // CRC32 of ordered user addons (priority >= 5; ignores DLCs)
    SimOptsPayload sim_opts;
    char           mods_summary[256];
    ModContentPayload content;      // Protocol v15
};
constexpr size_t PREBATTLE_PEER_V14_SIZE = sizeof(PreBattlePeerInfo) - sizeof(ModContentPayload);

struct PreBattleStatePayload {
    uint8_t        peer_received;       // 1 once peer PreBattlePeerInfo arrived
    uint8_t        host_agreed;
    uint8_t        client_agreed;
    uint8_t        review_requested;    // 1 when Host tried launching with diffs -> auto-open PRE-BATTLE tab
    uint8_t        local_backup_active; // 1 if local .coop_backup is active and will auto-restore after battle
    uint8_t        all_green;           // 1 if version + user mods + all sim opts match identically
    uint8_t        sim_diff_count;      // 0..SIM_OPT_COUNT
    uint8_t        mods_state;          // ModsState
    uint16_t       host_version;
    uint16_t       client_version;
    uint32_t       host_mods_crc;
    uint32_t       client_mods_crc;
    SimOptsPayload host_opts;
    SimOptsPayload client_opts;
    char           host_mods_summary[256];
    char           client_mods_summary[256];
    char           mods_diff[160];      // which mods differ, empty when none do
};

struct PreBattleActionPayload {
    uint8_t action;     // PreBattleActionKind
    uint8_t reserved[3];
};
#pragma pack(pop)

inline uint32_t crc32_compute(const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

} // namespace gtmf::proto
