// Reads live game state (read-only) for the two-PC comparison in common/diag.h.
#include "diag_capture.h"
#include "lockstep.h"
#include "plugin_host.h"
#include "../common/diag.h"
#include "../common/log.h"

#include <windows.h>
#include <intrin.h>
#include <cfloat>
#include <mutex>
#include <share.h>
#include <unordered_map>

namespace gtmf::diag_capture {
namespace {

using namespace diag;

struct RngNode { // MSVC std::map node, see HANDBOOK 2.3
    RngNode *left, *parent, *right;
    uint8_t color, is_nil, pad[6];
    uint32_t* state4;
    uint64_t unk28, unk30;
    const char* name;
    uint32_t code;
};
struct RngRaw { char name[40]; uint32_t code; uint32_t s[4]; };

constexpr uint32_t MAX_RNG = 16384, MAX_OBJ = 8192;
RngRaw   g_rng_raw[MAX_RNG];
Entry    g_obj_raw[MAX_OBJ];

struct RngLast { uint32_t state0; Moves moves; };
std::unordered_map<uint32_t, RngLast> g_rng_last; // simulation thread only

std::mutex g_mtx;
Tracker    g_tracker;
std::unordered_map<uint32_t, std::string> g_rng_names;
EnvInfo    g_local_env{};
bool       g_have_env = false;
uint32_t   g_last_turn = 0xFFFFFFFFu;
FILE*      g_report = nullptr;

// ---- Plain-C SEH readers (no C++ objects inside __try) ----

int seh_read_rng(void* objman) {
    __try {
        auto* head = *reinterpret_cast<RngNode**>(reinterpret_cast<uintptr_t>(objman) + 0x2598);
        if (!head) return -1;
        uint32_t n = 0;
        for (RngNode* cur = head->left; cur && cur != head && !cur->is_nil && n < MAX_RNG;) {
            if (cur->state4) {
                RngRaw& r = g_rng_raw[n++];
                memset(&r, 0, sizeof(r));
                if (cur->name) for (int i = 0; i < 39 && cur->name[i]; ++i) r.name[i] = cur->name[i];
                r.code = cur->code;
                memcpy(r.s, cur->state4, 16);
            }
            if (cur->right && !cur->right->is_nil) {
                cur = cur->right;
                while (cur->left && !cur->left->is_nil) cur = cur->left;
            } else {
                RngNode* p = cur->parent;
                while (p && !p->is_nil && cur == p->right) { cur = p; p = p->parent; }
                cur = p;
            }
        }
        return static_cast<int>(n);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void read_object(void* obj, uint8_t kind, uint32_t squad, Entry& e) { // caller holds SEH
    auto vt = *reinterpret_cast<void***>(obj);
    using Vec_t = const uint32_t*(__fastcall*)(void*);
    using Effect_t = float(__fastcall*)(void*);
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    e.id = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(obj) + 0x70);
    e.aux = squad;
    e.alive = reinterpret_cast<Effect_t>(vt[0x180 / 8])(obj) > 0.0f ? 1 : 0; // vt[0xD0] only says "is a soldier"
    if (const uint32_t* p = reinterpret_cast<Vec_t>(vt[0x58 / 8])(obj)) memcpy(e.v, p, 12);
    if (const uint32_t* d = reinterpret_cast<Vec_t>(vt[0x48 / 8])(obj)) memcpy(e.v + 3, d, 12);
}

// Same enumeration the engine's own placement saver uses (adv_game+0x66030); all getters are pure lookups.
int seh_read_units(void* intereff) {
    __try {
        void* divs = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(intereff) + 0x290);
        if (!divs) return -1;
        auto vt = *reinterpret_cast<void***>(divs);
        using List_t = uintptr_t(__fastcall*)(void*);
        using Unit_t = uintptr_t(__fastcall*)(void*, uint32_t);
        using Men_t = uintptr_t(__fastcall*)(void*, uint32_t, uint32_t, uint32_t);
        uintptr_t list = reinterpret_cast<List_t>(vt[0x88 / 8])(divs);
        const uint32_t* handles = *reinterpret_cast<const uint32_t**>(list);
        uint32_t cnt = *reinterpret_cast<uint32_t*>(list + 0x0C);
        if (!handles || cnt > 4096) return cnt ? -1 : 0;
        uint32_t n = 0;
        for (uint32_t i = 0; i < cnt && n + 64 < MAX_OBJ; ++i) {
            uint32_t h = handles[i];
            uintptr_t u = reinterpret_cast<Unit_t>(vt[0x58 / 8])(divs, h);
            if (!u) continue;
            uint32_t side = *reinterpret_cast<uint32_t*>(u + 0x60);
            Entry& sq = g_obj_raw[n++];
            memset(&sq, 0, sizeof(sq));
            sq.kind = K_SQUAD;
            sq.id = h;
            sq.v[0] = side;
            sq.v[1] = *reinterpret_cast<uint32_t*>(u + 0x3A8);
            static const uint32_t vehicle_off[3] = {0x40, 0x3B0, 0x3B8};
            for (int k = 0; k < 3; ++k) {
                void* veh = *reinterpret_cast<void**>(u + vehicle_off[k]);
                if (veh) { read_object(veh, K_VEHICLE, h, g_obj_raw[n++]); break; }
            }
            uintptr_t men = reinterpret_cast<Men_t>(vt[0x60 / 8])(divs, h, 1, side);
            void* const* arr = men ? *reinterpret_cast<void* const**>(men) : nullptr;
            uint32_t mc = arr ? *reinterpret_cast<uint32_t*>(men + 0x0C) : 0;
            if (mc > 256) mc = 0;
            for (uint32_t m = 0; m < mc && n < MAX_OBJ; ++m) {
                if (!arr[m]) continue;
                Entry& e = g_obj_raw[n++];
                read_object(arr[m], K_SOLDIER, h, e);
                sq.v[2]++;
                sq.v[3] += e.alive;
            }
        }
        return static_cast<int>(n);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// ---- Environment ----

EnvInfo gather_env() {
    EnvInfo e{};
    strncpy_s(e.version, MOD_VERSION, _TRUNCATE);
    int r[4];
    char brand[49] = {};
    for (int i = 0; i < 3; ++i) { __cpuid(r, 0x80000002 + i); memcpy(brand + i * 16, r, 16); }
    const char* b = brand;
    while (*b == ' ') ++b;
    strncpy_s(e.cpu, b, _TRUNCATE);
    strncpy_s(e.plugins, plugin_host::plugin_names().c_str(), _TRUNCATE);

    // May run on the IPC thread, so use the engine's own simulation mode (flush/denormals-zero) for the maths probes.
    const unsigned saved_csr = _mm_getcsr();
    _mm_setcsr(0x9FC0u);
    // Approximation instructions are implementation-defined; hash real results over 9 decades.
    e.rsqrt_hash = e.rcp_hash = e.libm_hash = 2166136261u;
    for (uint32_t i = 0; i < 8192; ++i) {
        uint32_t bits = 0x35000000u + i * 0x3D09u; // ~4.8e-7 .. ~1.5e3, exact on every PC
        float x;
        memcpy(&x, &bits, 4);
        float q = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(x)));
        float c = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(x)));
        e.rsqrt_hash = hash_words(&q, 4, e.rsqrt_hash);
        e.rcp_hash = hash_words(&c, 4, e.rcp_hash);
        float m[6] = {sinf(x), cosf(x), atan2f(x, 1.7f), powf(x, 0.37f), logf(x), expf(-x)};
        double dm[2] = {sin(static_cast<double>(x)), pow(static_cast<double>(x), 0.37)};
        e.libm_hash = hash_words(m, sizeof(m), e.libm_hash);
        e.libm_hash = hash_words(dm, sizeof(dm), e.libm_hash);
    }

    _mm_setcsr(saved_csr);

    if (HMODULE u = GetModuleHandleA("ucrtbase.dll")) {
        if (HRSRC rs = FindResourceA(u, MAKEINTRESOURCEA(1), MAKEINTRESOURCEA(16))) {
            DWORD sz = SizeofResource(u, rs);
            const auto* p = static_cast<const uint8_t*>(LockResource(LoadResource(u, rs)));
            for (DWORD o = 0; p && o + sizeof(VS_FIXEDFILEINFO) <= sz; o += 4) {
                const auto* fi = reinterpret_cast<const VS_FIXEDFILEINFO*>(p + o);
                if (fi->dwSignature == 0xFEEF04BD) { e.ucrt_ver[0] = fi->dwFileVersionMS; e.ucrt_ver[1] = fi->dwFileVersionLS; break; }
            }
        }
    }
    static const char* mods[ENV_MODULES] = {"base_main", "base_shell", "adv_game", "adv_physic", "adv_interf",
                                            "basic_game", "basic_physic", "adv_ai", "basic_render", "adv_render"};
    for (size_t i = 0; i < ENV_MODULES; ++i) {
        strncpy_s(e.modules[i].name, mods[i], _TRUNCATE);
        HMODULE h = GetModuleHandleA((std::string(mods[i]) + ".codelib").c_str());
        if (!h) continue;
        const auto* base = reinterpret_cast<const uint8_t*>(h);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        e.modules[i].timestamp = nt->FileHeader.TimeDateStamp;
        e.modules[i].image_size = nt->OptionalHeader.SizeOfImage;
    }
    return e;
}

void report_line(const std::string& s) {
    LOG_INFO("DIAG: %s", s.c_str());
    if (g_report) { fprintf(g_report, "%s\n", s.c_str()); fflush(g_report); }
}

void setup_locked() {
    if (g_have_env) return;
    g_have_env = true;
    g_local_env = gather_env();
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string p(exe);
    p.resize(p.find_last_of("\\/") + 1);
    p += "gtmf_coop\\logs\\desync_report_slot" + std::to_string(coop::LockstepManager::instance().slot()) + ".txt";
    g_report = _fsopen(p.c_str(), "w", _SH_DENYNO);
    g_tracker.log = report_line;
    g_tracker.rng_name = [](uint32_t id) { // called with g_mtx held
        auto it = g_rng_names.find(id);
        return it == g_rng_names.end() ? std::string() : it->second;
    };
    g_tracker.send_snapshot = [](uint32_t turn, const std::vector<Entry>& es) {
        SnapshotHeader h{turn, static_cast<uint32_t>(es.size())};
        std::vector<uint8_t> buf(sizeof(h) + es.size() * sizeof(Entry));
        memcpy(buf.data(), &h, sizeof(h));
        if (!es.empty()) memcpy(buf.data() + sizeof(h), es.data(), es.size() * sizeof(Entry));
        coop::LockstepManager::instance().send_diag(proto::MsgType::DiagSnapshot, buf.data(), buf.size());
    };
    report_line(std::string("GTMF Co-op desync report, mod v") + MOD_VERSION + ", this PC is the " +
                (coop::LockstepManager::instance().is_host() ? "HOST" : "CLIENT"));
}

} // namespace

uint16_t fp_mode() { return static_cast<uint16_t>(_mm_getcsr() & 0xFFC0u); }

static uint32_t rng_key(const RngRaw& r) { return hash_words(&r.code, 4, hash_words(r.name, strlen(r.name))); }

static void track_stage(int nr, int stage) {
    for (int i = 0; i < nr; ++i) {
        const uint32_t key = rng_key(g_rng_raw[i]), now = g_rng_raw[i].s[0];
        auto it = g_rng_last.find(key);
        if (it == g_rng_last.end()) {
            RngLast l{now, {}};
            l.moves.id = key;
            g_rng_last.emplace(key, l);
            continue;
        }
        if (it->second.state0 == now) continue;
        uint32_t n = lcg_draws_ahead(it->second.state0, now, 2000);
        uint16_t& slot = it->second.moves.draws[stage];
        slot = (n == 0 || slot == 0xFFFF) ? 0xFFFF : static_cast<uint16_t>(slot + n);
        it->second.state0 = now;
    }
}

void mark_stage(void* objman, int stage) {
    if (objman) track_stage(seh_read_rng(objman), stage);
}

void on_turn(void* objman, void* intereff, uint32_t turn, uint32_t sim_ms, bool battle,
             const std::vector<std::vector<uint8_t>>& events, const uint16_t fp[4]) {
    if (!objman || !intereff) return;
    int nr = seh_read_rng(objman);
    int no = seh_read_units(intereff);
    track_stage(nr, STAGES - 1);
    std::vector<Moves> moves;
    for (auto& kv : g_rng_last) {
        Moves& m = kv.second.moves;
        if (m.draws[0] | m.draws[1] | m.draws[2] | m.draws[3]) moves.push_back(m);
        memset(m.draws, 0, sizeof(m.draws));
    }
    if (g_rng_last.size() > MAX_RNG) g_rng_last.clear();

    Digest d{};
    d.turn = turn;
    d.sim_ms = sim_ms;
    d.battle = battle ? 1 : 0;
    d.capture_ok = (nr >= 0 && no >= 0) ? 1 : 0;
    d.event_count = static_cast<uint16_t>(events.size());
    memcpy(d.fp, fp, sizeof(d.fp));
    static uint16_t s_fp[4] = {};
    static int s_fp_logs = 0;
    if (memcmp(s_fp, fp, sizeof(s_fp)) != 0 && s_fp_logs++ < 40) {
        LOG_INFO("DIAG: turn %u floating-point mode start=%04X events=%04X tick=%04X paths=%04X", turn, fp[0], fp[1], fp[2], fp[3]);
    }
    memcpy(s_fp, fp, sizeof(s_fp));
    d.events_hash = 2166136261u;
    for (const auto& ev : events) d.events_hash = hash_words(ev.data(), ev.size(), d.events_hash);

    std::vector<Entry> es;
    es.reserve((nr > 0 ? nr : 0) + (no > 0 ? no : 0));

    std::lock_guard<std::mutex> lk(g_mtx);
    setup_locked();
    for (int i = 0; i < nr; ++i) {
        const RngRaw& r = g_rng_raw[i];
        Entry e{};
        e.kind = K_RNG;
        e.id = rng_key(r);
        memcpy(e.v, r.s, 16);
        if (g_rng_names.find(e.id) == g_rng_names.end()) g_rng_names[e.id] = fmt("%s/%08X", r.name, r.code);
        es.push_back(e);
    }
    for (int i = 0; i < no; ++i) es.push_back(g_obj_raw[i]);
    finalize(es, d);

    // Session (re)start: both peers are connected now, so introduce this PC.
    if (g_last_turn == 0xFFFFFFFFu || turn <= g_last_turn)
        coop::LockstepManager::instance().send_diag(proto::MsgType::DiagEnv, &g_local_env, sizeof(g_local_env));
    g_last_turn = turn;
    static bool s_warned = false;
    if (!d.capture_ok && !s_warned) {
        s_warned = true;
        report_line(fmt("Could not read game state (generators=%d, units=%d); comparison is off for such turns.", nr, no));
    }
    coop::LockstepManager::instance().send_diag(proto::MsgType::DiagDigest, &d, sizeof(d));
    g_tracker.on_local(d, std::move(es), std::move(moves));
}

bool on_message(proto::MsgType type, const uint8_t* data, size_t len) {
    if (type != proto::MsgType::DiagEnv && type != proto::MsgType::DiagDigest && type != proto::MsgType::DiagSnapshot) return false;
    std::lock_guard<std::mutex> lk(g_mtx);
    if (type == proto::MsgType::DiagEnv && len >= sizeof(EnvInfo)) {
        setup_locked();
        EnvInfo peer;
        memcpy(&peer, data, sizeof(peer));
        report_line("Comparing the two PCs:");
        for (const auto& s : compare_env(g_local_env, peer)) report_line("  " + s);
    } else if (type == proto::MsgType::DiagDigest && len >= sizeof(Digest)) {
        Digest d;
        memcpy(&d, data, sizeof(d));
        g_tracker.on_remote(d);
    } else if (type == proto::MsgType::DiagSnapshot && len >= sizeof(SnapshotHeader)) {
        SnapshotHeader h;
        memcpy(&h, data, sizeof(h));
        if (h.count > MAX_RNG + MAX_OBJ || len < sizeof(h) + h.count * sizeof(Entry)) return true;
        std::vector<Entry> es(h.count);
        if (h.count) memcpy(es.data(), data + sizeof(h), h.count * sizeof(Entry));
        g_tracker.on_remote_snapshot(h.turn, es);
    }
    return true;
}

std::string hud_text() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_tracker.hud();
}

UnitMatch unit_match() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return {g_tracker.last_compared(), (g_tracker.current_mask() & MASK_UNITS) != 0};
}

} // namespace gtmf::diag_capture
