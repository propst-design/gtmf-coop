#include "../src/common/diag.h"
#include <cstdlib>
using namespace gtmf::diag;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static std::vector<Entry> world(float x0) {
    std::vector<Entry> v;
    for (uint32_t i = 0; i < 5; ++i) { Entry e{}; e.kind = K_SOLDIER; e.id = 100 + i; e.aux = 7; e.alive = 1; e.v[0] = bits(i ? 10.0f * i : x0); v.push_back(e); }
    for (uint32_t i = 0; i < 3; ++i) { Entry e{}; e.kind = K_RNG; e.id = i / 2; e.v[0] = 50 + i; v.push_back(e); }
    return v;
}
struct Peer { Tracker t; std::vector<std::string> out; std::vector<std::pair<uint32_t, std::vector<Entry>>> snaps;
    Peer() { t.log = [this](const std::string& s) { out.push_back(s); }; t.send_snapshot = [this](uint32_t n, const std::vector<Entry>& e) { snaps.push_back({n, e}); }; }
    bool has(const char* s) { for (auto& l : out) if (l.find(s) != std::string::npos) return true; return false; } };
static Digest feed(Peer& p, uint32_t turn, bool battle, std::vector<Entry> w) {
    Digest d{}; d.turn = turn; d.battle = battle; d.capture_ok = 1; finalize(w, d); p.t.on_local(d, w); return d; }
static void step(Peer& a, Peer& b, uint32_t t, bool battle, float xa, float xb, bool shuffle = false) {
    auto wb = world(xb); if (shuffle) std::reverse(wb.begin(), wb.end());
    Digest da = feed(a, t, battle, world(xa)); b.t.on_remote(da);           // b receives before executing
    Digest db = feed(b, t, battle, wb); a.t.on_remote(db);
    for (auto& s : a.snaps) b.t.on_remote_snapshot(s.first, s.second); a.snaps.clear();
    for (auto& s : b.snaps) a.t.on_remote_snapshot(s.first, s.second); b.snaps.clear(); }

int main() {
    { Peer a, b; // order-independent, silent when equal
      for (uint32_t t = 0; t < 50; ++t) step(a, b, t, t >= 10, 1, 1, true);
      CHECK(a.has("both PCs match exactly")); CHECK(!a.has("difference")); CHECK(a.t.hud().empty()); }
    { Peer a, b; // rounding-sized drift mid-battle, same verdict on both sides
      for (uint32_t t = 0; t < 50; ++t) step(a, b, t, t >= 10, 1.0f, t >= 30 ? 1.000001f : 1.0f);
      for (Peer* p : {&a, &b}) { CHECK(p->has("BATTLE turn 30: first difference in soldiers")); CHECK(p->has("tiny")); CHECK(!p->t.hud().empty()); }
      int n = 0; for (auto& s : a.out) n += s.find("first difference") != std::string::npos; CHECK(n == 1); }
    { Peer a, b; // deployment difference that placement sync repairs, then one it does not
      for (uint32_t t = 0; t < 20; ++t) step(a, b, t, t >= 10, 1, t < 10 && t > 3 ? 40.0f : 1.0f);
      CHECK(a.t.last_compared() == 19); CHECK((a.t.current_mask() & MASK_UNITS) == 0); CHECK(a.has("DEPLOYMENT turn 4")); CHECK(a.has("large")); CHECK(a.has("match again")); CHECK(a.has("both PCs match exactly")); CHECK(a.t.hud().empty());
      for (uint32_t t = 0; t < 20; ++t) step(a, b, t, t >= 10, 1, t > 3 ? 40.0f : 1.0f); // new session restarts at 0
      CHECK(a.has("new battle session")); CHECK(a.has("do NOT match")); CHECK(!a.t.hud().empty());
      CHECK(a.t.last_compared() == 19); CHECK((a.t.current_mask() & MASK_UNITS) != 0); CHECK((b.t.current_mask() & MASK_UNITS) != 0); }
    { Peer a; for (uint32_t t = 0; t < 300; ++t) feed(a, t, false, world(1)); // old partner version
      CHECK(a.has("no diagnostic data")); a.t.on_remote_snapshot(1, world(1)); CHECK(a.has("too late")); }
    { Peer a, b; auto w = world(1); w.pop_back(); Digest da = feed(a, 0, false, world(1)), db = feed(b, 0, false, w);
      a.t.on_remote(db); a.t.on_remote_snapshot(0, w); CHECK(a.has("only here: generator")); (void)da; }
    CHECK(lcg_draws_ahead(0x578D4FC5u, 0xB6571692u) == 3); CHECK(lcg_draws_ahead(0xB6571692u, 0x578D4FC5u) == 0);
    { Peer a; auto w = world(1), v = world(1); v[5].v[0] = 51; Digest d{}; d.capture_ok = 1; finalize(w, d); finalize(v, d);
      a.t.on_local(d, w, {Moves{0, {0, 0, 3, 0}}}); a.t.on_remote_snapshot(0, v); CHECK(a.has("draws on this PC this turn: 3 simulation tick")); }
    { EnvInfo x{}, y{}; strcpy(x.cpu, "AMD"); strcpy(y.cpu, "Intel"); y.rsqrt_hash = 1; y.modules[2].timestamp = 9;
      std::string all; for (auto& s : compare_env(x, y)) all += s + "\n";
      CHECK(all.find("DIFFERENT CPU") != std::string::npos); CHECK(all.find("DIFFERENT rsqrtss") != std::string::npos);
      CHECK(all.find("DIFFERENT game file") != std::string::npos); CHECK(all.find("same maths") != std::string::npos); }
    printf("diag_test: all passed\n");
}
