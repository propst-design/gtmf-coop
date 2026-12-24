#pragma once
// Two-PC desync diagnostics: engine-independent fingerprinting & comparison (unit-tested in tests/diag_test.cpp).
// Each peer sends a small per-turn digest; when digests differ both peers exchange the full snapshot of that
// turn and log the same human-readable verdict, so either player's log alone is enough to diagnose a desync.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace gtmf::diag {

constexpr const char* MOD_VERSION = "0.4.6";

enum Kind : uint8_t { K_RNG = 0, K_SQUAD = 1, K_VEHICLE = 2, K_SOLDIER = 3, K_COUNT = 4 };
constexpr uint32_t MASK_UNITS = (1u << K_SQUAD) | (1u << K_VEHICLE) | (1u << K_SOLDIER); // where units stand
constexpr uint32_t BIT_ORDERS = 1u << K_COUNT; // committed events themselves differ
constexpr uint32_t BIT_FPMODE = 1u << (K_COUNT + 1); // floating-point mode while simulating differs
inline const char* kind_name(int k) {
    static const char* n[] = {"random numbers", "squads", "vehicles", "soldiers", "orders", "floating-point mode"};
    return (k >= 0 && k <= K_COUNT + 1) ? n[k] : "?";
}

#pragma pack(push, 1)
struct Entry {
    uint8_t  kind;
    uint8_t  alive;
    uint16_t ord;   // disambiguates duplicate ids
    uint32_t id;    // generator key / squad handle / object creation id
    uint32_t aux;   // owning squad handle
    uint32_t v[6];  // RNG: state[4]; squad: side,flags,men,alive; object: pos xyz, dir xyz (raw float bits)
};
struct Digest {
    uint32_t turn;
    uint32_t sim_ms;
    uint8_t  battle;     // 0 = deployment, 1 = battle phase
    uint8_t  capture_ok;
    uint16_t event_count;
    uint32_t events_hash;
    uint16_t fp[4];      // MXCSR mode: turn start, after events, after tick, after path drain
    uint32_t hash[K_COUNT];
    uint32_t count[K_COUNT];
};
struct SnapshotHeader {
    uint32_t turn;
    uint32_t count;
};
struct ModuleId {
    char     name[20];
    uint32_t timestamp;
    uint32_t image_size;
};
constexpr size_t ENV_MODULES = 10;
struct EnvInfo {
    char     version[16];
    char     cpu[64];
    char     plugins[128];
    uint32_t rsqrt_hash;
    uint32_t rcp_hash;
    uint32_t libm_hash;
    uint32_t ucrt_ver[2];
    ModuleId modules[ENV_MODULES];
};
#pragma pack(pop)

inline uint32_t hash_words(const void* p, size_t bytes, uint32_t h = 2166136261u) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < bytes; ++i) h = (h ^ b[i]) * 16777619u;
    return h;
}

inline bool entry_less(const Entry& a, const Entry& b) {
    if (a.kind != b.kind) return a.kind < b.kind;
    if (a.id != b.id) return a.id < b.id;
    if (a.ord != b.ord) return a.ord < b.ord;
    return memcmp(a.v, b.v, sizeof(a.v)) < 0;
}

// Canonical order: the engine's containers iterate in process-dependent (pointer) order.
inline void finalize(std::vector<Entry>& es, Digest& d) {
    for (auto& e : es) e.ord = 0;
    std::sort(es.begin(), es.end(), entry_less);
    for (size_t i = 1; i < es.size(); ++i)
        if (es[i].kind == es[i - 1].kind && es[i].id == es[i - 1].id) es[i].ord = static_cast<uint16_t>(es[i - 1].ord + 1);
    for (int k = 0; k < K_COUNT; ++k) { d.hash[k] = 2166136261u; d.count[k] = 0; }
    for (const auto& e : es) {
        if (e.kind >= K_COUNT) continue;
        d.hash[e.kind] = hash_words(&e, sizeof(e), d.hash[e.kind]);
        d.count[e.kind]++;
    }
}

inline uint32_t digest_diff(const Digest& a, const Digest& b) {
    uint32_t m = 0;
    for (int k = 0; k < K_COUNT; ++k)
        if (a.hash[k] != b.hash[k] || a.count[k] != b.count[k]) m |= 1u << k;
    if (a.events_hash != b.events_hash || a.event_count != b.event_count) m |= BIT_ORDERS;
    if (memcmp(a.fp, b.fp, sizeof(a.fp)) != 0) m |= BIT_FPMODE;
    return m;
}

inline std::string mask_text(uint32_t m) {
    std::string s;
    for (int k = 0; k <= K_COUNT + 1; ++k)
        if (m & (1u << k)) { if (!s.empty()) s += " + "; s += kind_name(k); }
    return s.empty() ? "nothing" : s;
}

inline std::string fmt(const char* f, ...) {
    char b[768];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}

// Engine LCG (verified live: x = x * 1664525 + 1013904223). Returns how many draws `to` is ahead of `from`, or 0.
inline uint32_t lcg_draws_ahead(uint32_t from, uint32_t to, uint32_t limit = 20000) {
    for (uint32_t n = 1; n <= limit; ++n) {
        from = from * 1664525u + 1013904223u;
        if (from == to) return n;
    }
    return 0;
}

// Local-only: how many draws one generator made in each part of a turn.
constexpr int STAGES = 4;
inline const char* stage_name(int s) {
    static const char* n[STAGES] = {"between turns (rendering/UI)", "applying orders", "simulation tick", "after tick (paths/terrain)"};
    return n[s];
}
struct Moves {
    uint32_t id;
    uint16_t draws[STAGES]; // 0xFFFF = moved by an unknown amount (reseeded or restored)
};

class Tracker {
public:
    std::function<void(const std::string&)> log;
    std::function<void(uint32_t turn, const std::vector<Entry>&)> send_snapshot;
    std::function<std::string(uint32_t)> rng_name; // generator key -> name

    static constexpr size_t RING = 256;    // 12.8 s at 50 ms: far beyond any playable latency
    static constexpr int    MAX_REPORTS = 12;

    void on_local(const Digest& d, std::vector<Entry> es, std::vector<Moves> moves = {}) {
        if (have_local_ && d.turn <= last_local_) reset_session();
        have_local_ = true;
        last_local_ = d.turn;
        ring_[d.turn] = {d, std::move(es), std::move(moves)};
        while (ring_.size() > RING) ring_.erase(ring_.begin());
        auto it = remote_.find(d.turn);
        if (it != remote_.end()) {
            Digest r = it->second;
            remote_.erase(it);
            compare(d, r);
        } else if (!peer_seen_ && !warned_silent_ && d.turn >= 200) {
            warned_silent_ = true;
            emit("Partner's mod has sent no diagnostic data. Both PCs need v" + std::string(MOD_VERSION) + " or newer.");
        }
    }

    void on_remote(const Digest& d) {
        if (peer_seen_ && d.turn <= last_remote_) remote_.clear();
        peer_seen_ = true;
        last_remote_ = d.turn;
        auto it = ring_.find(d.turn);
        if (it != ring_.end()) compare(it->second.d, d);
        else {
            remote_[d.turn] = d;
            while (remote_.size() > 1024) remote_.erase(remote_.begin());
        }
    }

    void on_remote_snapshot(uint32_t turn, const std::vector<Entry>& theirs) {
        auto it = ring_.find(turn);
        if (it == ring_.end()) {
            emit(fmt("Turn %u: partner's details arrived too late to compare.", turn));
            return;
        }
        describe(turn, it->second.es, theirs, it->second.moves);
    }

    uint32_t current_mask() const { return mask_; }
    uint32_t last_compared() const { return last_compared_; } // newest turn both PCs were compared on; 0 = none yet
    // Short text for the HUD; empty until a battle-phase difference is found.
    const std::string& hud() const { return hud_; }

private:
    struct Rec { Digest d; std::vector<Entry> es; std::vector<Moves> moves; };
    std::map<uint32_t, Rec> ring_;
    std::map<uint32_t, Digest> remote_;
    bool have_local_ = false, peer_seen_ = false, warned_silent_ = false, started_ = false, any_compared_ = false;
    uint32_t last_local_ = 0, last_remote_ = 0, mask_ = 0, compared_ = 0, last_compared_ = 0;
    int reports_ = 0, fp_lines_ = 0;
    std::string hud_;

    void emit(const std::string& s) { if (log) log(s); }

    void reset_session() {
        ring_.clear();
        mask_ = 0; compared_ = 0; last_compared_ = 0; reports_ = 0; fp_lines_ = 0;
        started_ = any_compared_ = warned_silent_ = false;
        hud_.clear();
        emit("---- new battle session ----");
    }

    void request_details(uint32_t turn) {
        if (reports_ >= MAX_REPORTS) return;
        ++reports_;
        auto it = ring_.find(turn);
        if (it != ring_.end() && send_snapshot) send_snapshot(turn, it->second.es);
    }

    void compare(const Digest& l, const Digest& r) {
        if (!l.capture_ok || !r.capture_ok) return;
        uint32_t m = digest_diff(l, r);
        ++compared_;
        last_compared_ = l.turn;
        if (!any_compared_) {
            any_compared_ = true;
            emit(fmt("Turn %u: comparing with partner (you: %u squads, %u vehicles, %u soldiers, %u generators; differs: %s).",
                     l.turn, l.count[K_SQUAD], l.count[K_VEHICLE], l.count[K_SOLDIER], l.count[K_RNG], mask_text(m).c_str()));
        }
        if (l.battle != r.battle) {
            emit(fmt("Turn %u: one PC is in deployment while the other is already in battle.", l.turn));
        }
        const char* phase = l.battle ? "BATTLE" : "DEPLOYMENT";
        bool start = l.battle && !started_;
        if (start) {
            started_ = true;
            if (m) {
                emit(fmt("BATTLE START (turn %u): the two PCs do NOT match. Differs: %s.", l.turn, mask_text(m).c_str()));
                hud_ = "START STATE DIFFERS: " + mask_text(m);
            } else {
                emit(fmt("BATTLE START (turn %u): both PCs match exactly.", l.turn));
            }
        }
        uint32_t added = m & ~mask_, gone = mask_ & ~m;
        if (added && !start) {
            emit(fmt("%s turn %u: first difference in %s%s.", phase, l.turn, mask_text(added).c_str(),
                     mask_ ? (" (already different: " + mask_text(mask_ & m) + ")").c_str() : ""));
            if (l.battle && hud_.empty()) hud_ = fmt("T%u FIRST DIFF: ", l.turn) + mask_text(added);
        }
        if ((added & BIT_FPMODE) && fp_lines_++ < 6)
            emit(fmt("  floating-point mode by stage (start/events/tick/paths): here %04X %04X %04X %04X, partner %04X %04X %04X %04X",
                     l.fp[0], l.fp[1], l.fp[2], l.fp[3], r.fp[0], r.fp[1], r.fp[2], r.fp[3]));
        if (gone && !m) emit(fmt("%s turn %u: PCs match again.", phase, l.turn));
        if ((added | (start ? m : 0u)) & ~(BIT_FPMODE | BIT_ORDERS)) request_details(l.turn);
        if (l.battle && !m && compared_ % 1200 == 0) emit(fmt("Turn %u: still matching exactly.", l.turn));
        mask_ = m;
    }

    static float f(uint32_t bits) { float x; memcpy(&x, &bits, 4); return x; }

    void describe(uint32_t turn, const std::vector<Entry>& mine, const std::vector<Entry>& theirs,
                  const std::vector<Moves>& moves) {
        size_t i = 0, j = 0;
        int differing[K_COUNT] = {}, only_me[K_COUNT] = {}, only_peer[K_COUNT] = {}, shown[K_COUNT] = {};
        float max_move[K_COUNT] = {};
        std::vector<std::string> lines;
        auto key_less = [](const Entry& a, const Entry& b) {
            if (a.kind != b.kind) return a.kind < b.kind;
            if (a.id != b.id) return a.id < b.id;
            return a.ord < b.ord;
        };
        while (i < mine.size() || j < theirs.size()) {
            if (j >= theirs.size() || (i < mine.size() && key_less(mine[i], theirs[j]))) {
                const Entry& a = mine[i++];
                if (a.kind < K_COUNT && only_me[a.kind]++ < 3) lines.push_back("  only here: " + label(a));
                continue;
            }
            if (i >= mine.size() || key_less(theirs[j], mine[i])) {
                const Entry& b = theirs[j++];
                if (b.kind < K_COUNT && only_peer[b.kind]++ < 3) lines.push_back("  only on partner's PC: " + label(b));
                continue;
            }
            const Entry& a = mine[i++];
            const Entry& b = theirs[j++];
            if (a.kind >= K_COUNT || memcmp(&a, &b, sizeof(Entry)) == 0) continue;
            differing[a.kind]++;
            float dist = 0;
            if (a.kind >= K_VEHICLE) {
                float dx = f(a.v[0]) - f(b.v[0]), dy = f(a.v[1]) - f(b.v[1]), dz = f(a.v[2]) - f(b.v[2]);
                dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist > max_move[a.kind]) max_move[a.kind] = dist;
            }
            if (shown[a.kind]++ >= 5) continue;
            if (a.kind == K_RNG) {
                std::string s = fmt("  %s: here %08X, partner %08X", label(a).c_str(), a.v[0], b.v[0]);
                if (uint32_t n = lcg_draws_ahead(a.v[0], b.v[0])) s += fmt(" (partner drew %u more)", n);
                else if (uint32_t k = lcg_draws_ahead(b.v[0], a.v[0])) s += fmt(" (this PC drew %u more)", k);
                lines.push_back(s);
                std::string when;
                for (const auto& mv : moves) {
                    if (mv.id != a.id) continue;
                    for (int st = 0; st < STAGES; ++st)
                        if (mv.draws[st]) when += fmt("%s%s %s", when.empty() ? "" : ", ", mv.draws[st] == 0xFFFF ? "reset" : std::to_string(mv.draws[st]).c_str(), stage_name(st));
                }
                if (!moves.empty()) lines.push_back("    draws on this PC this turn: " + (when.empty() ? std::string("none") : when));
            } else if (a.kind == K_SQUAD)
                lines.push_back(fmt("  %s: here side=%u flags=%08X men=%u alive=%u, partner side=%u flags=%08X men=%u alive=%u",
                                    label(a).c_str(), a.v[0], a.v[1], a.v[2], a.v[3], b.v[0], b.v[1], b.v[2], b.v[3]));
            else
                lines.push_back(fmt("  %s: here (%.4f, %.4f, %.4f), partner (%.4f, %.4f, %.4f), %.6f m apart%s%s", label(a).c_str(),
                                    f(a.v[0]), f(a.v[1]), f(a.v[2]), f(b.v[0]), f(b.v[1]), f(b.v[2]), dist,
                                    dist == 0 && memcmp(a.v + 3, b.v + 3, 12) ? ", facing differs" : "",
                                    a.alive != b.alive ? ", alive differs" : ""));
        }
        emit(fmt("Details for turn %u:", turn));
        for (int k = 0; k < K_COUNT; ++k) {
            if (!differing[k] && !only_me[k] && !only_peer[k]) continue;
            std::string s = fmt("  %s: %d differ, %d only here, %d only on partner's PC", kind_name(k), differing[k], only_me[k], only_peer[k]);
            if (k >= K_VEHICLE && differing[k]) {
                s += fmt(", furthest %.6f m apart", max_move[k]);
                s += max_move[k] < 0.01f ? " (tiny: caught right after it began; the cause can be anything, not only CPU maths)" : " (large: looks like different placement or orders, or drift that began earlier)";
            }
            emit(s);
        }
        for (const auto& s : lines) emit(s);
    }

    std::string label(const Entry& e) const {
        if (e.kind == K_RNG) {
            std::string n = rng_name ? rng_name(e.id) : std::string();
            return n.empty() ? fmt("generator %08X#%u", e.id, e.ord) : fmt("generator '%s'#%u", n.c_str(), e.ord);
        }
        if (e.kind == K_SQUAD) return fmt("squad %08X", e.id);
        return fmt("%s %08X (squad %08X)", e.kind == K_VEHICLE ? "vehicle" : "soldier", e.id, e.aux);
    }
};

// Lines describing the partner's PC and everything about it that differs from ours.
inline std::vector<std::string> compare_env(const EnvInfo& me, const EnvInfo& peer) {
    std::vector<std::string> out;
    auto str = [](const char* s, size_t n) { return std::string(s, strnlen(s, n)); };
    auto cmp = [&](const char* what, const std::string& a, const std::string& b) {
        if (a != b) out.push_back(fmt("DIFFERENT %s: here '%s', partner '%s'", what, a.c_str(), b.c_str()));
        else out.push_back(fmt("same %s: %s", what, a.c_str()));
    };
    cmp("co-op mod version", str(me.version, sizeof(me.version)), str(peer.version, sizeof(peer.version)));
    cmp("CPU", str(me.cpu, sizeof(me.cpu)), str(peer.cpu, sizeof(peer.cpu)));
    cmp("plugins", str(me.plugins, sizeof(me.plugins)), str(peer.plugins, sizeof(peer.plugins)));
    cmp("rsqrtss results (harmless, co-op uses exact maths instead)", fmt("%08X", me.rsqrt_hash), fmt("%08X", peer.rsqrt_hash));
    cmp("rcpss results (harmless, co-op uses exact maths instead)", fmt("%08X", me.rcp_hash), fmt("%08X", peer.rcp_hash));
    cmp("maths library results", fmt("%08X", me.libm_hash), fmt("%08X", peer.libm_hash));
    cmp("Windows C runtime", fmt("%u.%u.%u.%u", me.ucrt_ver[0] >> 16, me.ucrt_ver[0] & 0xFFFF, me.ucrt_ver[1] >> 16, me.ucrt_ver[1] & 0xFFFF),
        fmt("%u.%u.%u.%u", peer.ucrt_ver[0] >> 16, peer.ucrt_ver[0] & 0xFFFF, peer.ucrt_ver[1] >> 16, peer.ucrt_ver[1] & 0xFFFF));
    int bad = 0;
    for (size_t i = 0; i < ENV_MODULES; ++i) {
        const auto &a = me.modules[i], &b = peer.modules[i];
        if (a.timestamp == b.timestamp && a.image_size == b.image_size) continue;
        ++bad;
        out.push_back(fmt("DIFFERENT game file %s: here %08X/%X, partner %08X/%X", str(a.name, sizeof(a.name)).c_str(),
                          a.timestamp, a.image_size, b.timestamp, b.image_size));
    }
    if (!bad) out.push_back("same game build");
    return out;
}

} // namespace gtmf::diag
