#include "smooth_units.h"
#include "../common/hook.h"
#include "../common/log.h"
#include <windows.h>
#include <intrin.h>
#include <xmmintrin.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <mutex>
#include <vector>

namespace gtmf::smooth_units {
namespace {

// RVAs / byte offsets, build of Dec 27 2026
constexpr uint32_t GOBJ_VTABLE = 0xEBDD8, GOBJ_VT_NODE = 0x100, GOBJ_VT_BONES = 0x108, GOBJ_VT_WORLD = 0xF8;
constexpr uint32_t GOBJ_NODE_FN = 0x19400, GOBJ_BONES_FN = 0x194E0, GOBJ_WORLD_FN = 0x15150;
constexpr uint32_t PILEFF_VTABLE = 0x200710, PILEFF_VT_SUBMIT = 0x38, PILEFF_SUBMIT_FN = 0x100480;
constexpr uint32_t TRACER_VTABLE = 0x200A88, TRACER_VT_REMOVE = 0x20, TRACER_REMOVE_FN = 0x104770, TRACER_DRAW_FN = 0x1034A0;
constexpr uint32_t CAM_FOLLOW_FN = 0xECA20;                       // basic_game: a followed unit hands the camera its matrix
constexpr size_t CAM_TARGET = 0x260, CAM_EYE = 0x2E0, CAM_ATTACHED = 0x408, CAM_POS_ONLY = 0x430;
constexpr uint32_t SCENE_LO = 0x42C40, SCENE_HI = 0x48040;        // i_scenecplx code in adv_render
constexpr uint32_t SKIN_RET_DRAW = 0x453ED, SKIN_RET_DRAW2 = 0x45F8E; // skinned meshes (crew, soldiers) read raw bone poses here
constexpr uint32_t CPLX_VTABLE = 0xC0580, CPLX_VT_PLACE = 0x38, CPLX_PLACE_FN = 0x43E90;
constexpr size_t CPLX_RECORDS = 0x198, RECORD_STRIDE = 0x120;
constexpr size_t OFF_WORLD = 0x168, OFF_WORLD_CAP = 0x178, OFF_GROUPS = 0x240;
constexpr size_t NODE_STRIDE = 0x140, NODE_LODS = 0x24, NODE_WORLD = 0x38, NODE_LOCAL = 0x54, LOD_STRIDE = 0x40;
constexpr uint32_t IDX_MASK = 0xFFFFFF;
constexpr float SNAP_DIST2 = 8.0f * 8.0f; // further than this in one turn is a teleport, not movement

struct alignas(16) Mat { __m128 r[4]; };

struct Hist {
    Mat prev, cur;
    std::atomic<uint32_t> lock{0};
    uint32_t turn = 0;
    bool moving = false;
};

struct Track { std::vector<Mat> links; Mat hull; uint32_t turn = 0; uint32_t phase = 0; };
struct TrackHull {
    Mat prev, cur;
    uint32_t turn = 0;
    bool moving = false;
    float offset = 0.0f, odometer = 0.0f; // of the engine's track at the last turn
    float roll = 0.0f;                    // links the belt advanced during the last turn, signed
};

using Node_t   = void(__fastcall*)(uint8_t*, uint32_t, Mat*, uint32_t);
using World_t  = const Mat*(__fastcall*)(uint8_t*, uint32_t);
using Bones_t  = void(__fastcall*)(uint8_t*, uint32_t, const uint32_t*, uint8_t*, uint32_t, uint32_t);
using Follow_t = uint8_t(__fastcall*)(uint8_t*, void*, float, const Mat*, const void*);
using TracerDraw_t   = void(__fastcall*)(uint8_t*, float);
using TracerRemove_t = void(__fastcall*)(uint8_t*, uint32_t);
using Place_t  = void(__fastcall*)(uint8_t*, uint32_t, const Mat*);
using Submit_t = void(__fastcall*)(void*, uint32_t, const Mat*, uint32_t, uint32_t, const __m128*);

Node_t   o_node = nullptr;
Bones_t  o_bones = nullptr;
World_t  o_world = nullptr;
Submit_t o_submit = nullptr;
TracerRemove_t o_tracer_remove = nullptr;
Place_t  o_place = nullptr;
hook::InlineHook g_hk_follow, g_hk_tracers;

struct { Mat prev, cur; uint32_t turn = 0; void* target = nullptr; } g_follow; // main thread only

// One shell or tracer. The engine stores the start and end of its last simulated step.
struct Tracer { __m128 raw0, raw1, head, tail; uint32_t turn = 0; bool drawn = false; };
struct TracerEntry { __m128 p0, p1; uint32_t color; float scale; uint32_t pad[2]; int32_t trail; uint32_t type; uint32_t pad2[2]; };
static_assert(sizeof(TracerEntry) == 0x40, "tracer entry layout");
std::unordered_map<uint32_t, Tracer> g_tracers;      // main thread only, by the engine's tracer id
std::vector<std::pair<TracerEntry*, std::pair<__m128, __m128>>> g_tracer_restore;
uint8_t* g_tracer_eff = nullptr;
uint32_t g_tracer_turn = 0; // last turn the engine drew them itself

uintptr_t g_scene_lo = 0, g_scene_hi = 0;
bool g_installed = false, g_enabled = false, g_stats = false;
std::atomic<bool> g_active{false};
std::atomic<uint32_t> g_turn{1};
std::atomic<float> g_alpha{1.0f};

std::unique_ptr<Hist[]> g_hist;
std::atomic<uint32_t> g_hist_n{0};
std::atomic<uint8_t*> g_gobj{nullptr};

void* g_pileff = nullptr;
std::unordered_map<uint32_t, Track> g_tracks;       // last turn's submissions
std::unordered_map<uint32_t, TrackHull> g_hulls;

double g_freq = 0.0, g_turn_start = 0.0, g_period = 0.05, g_last_frame = 0.0, g_last_pop = 0.0;
std::atomic<uint32_t> n_bones{0}, n_blend{0}, n_snap{0}, n_late{0};
std::atomic<uint64_t> n_ticks{0};

inline Mat load(const void* p) {
    const float* f = static_cast<const float*>(p);
    return {{_mm_loadu_ps(f), _mm_loadu_ps(f + 4), _mm_loadu_ps(f + 8), _mm_loadu_ps(f + 12)}};
}
inline void store(void* p, const Mat& m) {
    float* f = static_cast<float*>(p);
    for (int i = 0; i < 4; ++i) _mm_storeu_ps(f + 4 * i, m.r[i]);
}
inline __m128 xform(__m128 v, const Mat& m) { // row vector * matrix
    __m128 a = _mm_mul_ps(_mm_shuffle_ps(v, v, 0x00), m.r[0]);
    __m128 b = _mm_mul_ps(_mm_shuffle_ps(v, v, 0x55), m.r[1]);
    __m128 c = _mm_mul_ps(_mm_shuffle_ps(v, v, 0xAA), m.r[2]);
    __m128 d = _mm_mul_ps(_mm_shuffle_ps(v, v, 0xFF), m.r[3]);
    return _mm_add_ps(_mm_add_ps(a, b), _mm_add_ps(c, d));
}
inline Mat mul(const Mat& a, const Mat& b) { return {{xform(a.r[0], b), xform(a.r[1], b), xform(a.r[2], b), xform(a.r[3], b)}}; }
inline float dot3(__m128 a, __m128 b) {
    alignas(16) float f[4];
    _mm_store_ps(f, _mm_mul_ps(a, b));
    return f[0] + f[1] + f[2];
}
inline __m128 cross(__m128 a, __m128 b) {
    __m128 a1 = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), b1 = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1));
    __m128 c = _mm_sub_ps(_mm_mul_ps(a, b1), _mm_mul_ps(a1, b));
    return _mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 0, 2, 1));
}
inline bool same(const Mat& a, const Mat& b) { return memcmp(&a, &b, sizeof(Mat)) == 0; }

// Position is linear. Axes are blended, then made perpendicular again at the current pose's own scale and handedness,
// so fast-turning parts (wheels) do not shrink half way.
Mat blend(const Mat& p, const Mat& c, float t) {
    const __m128 vt = _mm_set1_ps(t);
    auto lerp = [&](int i) { return _mm_add_ps(p.r[i], _mm_mul_ps(_mm_sub_ps(c.r[i], p.r[i]), vt)); };
    Mat o;
    o.r[3] = lerp(3);
    const float l0 = dot3(c.r[0], c.r[0]), l1 = dot3(c.r[1], c.r[1]), l2 = dot3(c.r[2], c.r[2]);
    __m128 x = lerp(0), y = lerp(1);
    const float xx = dot3(x, x);
    if (!(xx > 0.05f * l0) || !(l1 > 1e-12f) || !(l2 > 1e-12f)) { o.r[0] = c.r[0]; o.r[1] = c.r[1]; o.r[2] = c.r[2]; return o; }
    y = _mm_sub_ps(y, _mm_mul_ps(x, _mm_set1_ps(dot3(x, y) / xx)));
    const float yy = dot3(y, y);
    if (!(yy > 0.05f * l1)) { o.r[0] = c.r[0]; o.r[1] = c.r[1]; o.r[2] = c.r[2]; return o; }
    x = _mm_mul_ps(x, _mm_set1_ps(std::sqrt(l0 / xx)));
    y = _mm_mul_ps(y, _mm_set1_ps(std::sqrt(l1 / yy)));
    __m128 z = cross(x, y);
    const float zz = dot3(z, z);
    const float sign = dot3(cross(c.r[0], c.r[1]), c.r[2]) < 0.0f ? -1.0f : 1.0f;
    z = _mm_mul_ps(z, _mm_set1_ps(sign * std::sqrt(l2 / (zz > 1e-20f ? zz : 1e-20f))));
    o.r[0] = x; o.r[1] = y; o.r[2] = z;
    return o;
}

bool jumped(const Mat& a, const Mat& b) {
    const __m128 d = _mm_sub_ps(a.r[3], b.r[3]);
    return !(dot3(d, d) < SNAP_DIST2);
}

// True if the world matrix is between two poses; `out` is then the pose to draw.
bool glide(uint32_t idx, const Mat& now, Mat& out) {
    if (idx >= g_hist_n.load(std::memory_order_acquire)) return false;
    Hist& h = g_hist[idx];
    while (h.lock.exchange(1, std::memory_order_acquire)) _mm_pause();
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    if (h.turn != turn) {
        const bool known = h.turn + 1 == turn && !jumped(h.cur, now);
        if (!known) n_snap.fetch_add(1, std::memory_order_relaxed);
        h.prev = known ? h.cur : now;
        h.cur = now;
        h.turn = turn;
        h.moving = !same(h.prev, h.cur);
    } else if (!same(h.cur, now)) {
        // Updated again within the turn, as parts attached to something else can be. Keep where it came from, or it would
        // jump to the end of the turn while whatever it sits on is still gliding there.
        n_late.fetch_add(1, std::memory_order_relaxed);
        if (jumped(h.prev, now)) h.prev = now;
        h.cur = now;
        h.moving = !same(h.prev, h.cur);
    }
    const bool moving = h.moving;
    if (moving) out = blend(h.prev, h.cur, g_alpha.load(std::memory_order_relaxed));
    h.lock.store(0, std::memory_order_release);
    return moving;
}

const uint8_t* group_nodes(const uint8_t* gobj, uint32_t id) {
    const uint8_t* groups = *reinterpret_cast<uint8_t* const*>(gobj + OFF_GROUPS);
    return *reinterpret_cast<uint8_t* const*>(groups + (static_cast<size_t>(id >> 10) << 6));
}

// The engine has already filled `out` (and refreshed its lazily computed world matrix), so this only reads.
bool smooth_node(const uint8_t* gobj, const uint8_t* node, uint32_t lod, void* out) {
    const uint8_t* world = *reinterpret_cast<uint8_t* const*>(gobj + OFF_WORLD);
    const uint32_t idx = *reinterpret_cast<const uint32_t*>(node + NODE_WORLD) & IDX_MASK;
    uint32_t local = 0xFFFFFFFFu;
    if (*reinterpret_cast<const uint32_t*>(node + NODE_LODS) > lod)
        local = *reinterpret_cast<const uint32_t*>(node + NODE_LOCAL + static_cast<size_t>(lod) * LOD_STRIDE);
    if (local == 0xFFFFFFFEu) return false; // hidden part
    Mat w;
    if (!glide(idx, load(world + static_cast<size_t>(idx) * 64), w)) return false;
    if (local != 0xFFFFFFFFu && !(local & 0x20000000u)) {
        const Mat l = load(world + static_cast<size_t>(local & IDX_MASK) * 64);
        if (local & 0x80000000u) w.r[3] = xform(l.r[3], w);
        else w = mul(l, w);
    }
    store(out, w);
    return true;
}

// Markings and shell holes ("marks") are not drawn by the renderer itself: adv_game+0xF7B60 asks for the node each one sits on.
constexpr uintptr_t MARKS_RET = 0xF7CBC;
uintptr_t g_marks_ret = 0;

bool from_scene(void* ret) {
    const auto r = reinterpret_cast<uintptr_t>(ret);
    return ((r >= g_scene_lo && r < g_scene_hi) || r == g_marks_ret) && g_active.load(std::memory_order_relaxed);
}

void smooth_bones(uint8_t* gobj, uint32_t id, const uint32_t* list, uint8_t* out, uint32_t count, uint32_t lod) {
    __try {
        const uint8_t* nodes = group_nodes(gobj, id);
        uint32_t moved = 0;
        for (uint32_t i = 0; i < count; ++i)
            moved += smooth_node(gobj, nodes + static_cast<size_t>(list[i]) * NODE_STRIDE, lod, out + static_cast<size_t>(i) * 64);
        n_bones.fetch_add(count, std::memory_order_relaxed);
        n_blend.fetch_add(moved, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_enabled = false; g_active.store(false);
    }
}

void __fastcall Detour_Bones(uint8_t* gobj, uint32_t id, const uint32_t* list, uint8_t* out, uint32_t count, uint32_t lod) {
    o_bones(gobj, id, list, out, count, lod);
    if (id == 0xFFFFFFFFu || !from_scene(_ReturnAddress())) return;
    g_gobj.store(gobj, std::memory_order_relaxed);
    const uint64_t t0 = g_stats ? __rdtsc() : 0;
    smooth_bones(gobj, id, list, out, count, lod);
    if (g_stats) n_ticks.fetch_add(__rdtsc() - t0, std::memory_order_relaxed);
}

void smooth_one(uint8_t* gobj, uint32_t id, Mat* out, uint32_t lod) {
    __try {
        smooth_node(gobj, group_nodes(gobj, id) + static_cast<size_t>(id & 0x3FF) * NODE_STRIDE, lod, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_enabled = false; g_active.store(false);
    }
}

void __fastcall Detour_Node(uint8_t* gobj, uint32_t id, Mat* out, uint32_t lod) {
    o_node(gobj, id, out, lod);
    if (id == 0xFFFFFFFFu || !from_scene(_ReturnAddress())) return;
    smooth_one(gobj, id, out, lod);
}

// Skinned meshes do not use the two calls above: the renderer asks for each bone's world matrix and multiplies it into the
// skin itself, copying it right away. Hand it a gliding copy; every other caller gets the engine's own matrix.
bool smooth_world(const uint8_t* gobj, const Mat* m, Mat& out) {
    __try {
        const auto off = reinterpret_cast<uintptr_t>(m) - *reinterpret_cast<const uintptr_t*>(gobj + OFF_WORLD);
        return glide(static_cast<uint32_t>(off / sizeof(Mat)), load(m), out);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

const Mat* __fastcall Detour_World(uint8_t* gobj, uint32_t id) {
    const Mat* m = o_world(gobj, id);
    if (id == 0xFFFFFFFFu || !g_active.load(std::memory_order_relaxed)) return m;
    const auto at = reinterpret_cast<uintptr_t>(_ReturnAddress()) - g_scene_lo + SCENE_LO;
    if (at != SKIN_RET_DRAW && at != SKIN_RET_DRAW2) return m;
    static thread_local Mat tl_out;
    return smooth_world(gobj, m, tl_out) ? &tl_out : m;
}

// The engine's track (adv_physic, stride 0x410), which starts with the hull matrix it submits.
constexpr uintptr_t TRACK_OFFSET = 0x16C, TRACK_ODOMETER = 0x198, TRACK_PITCH = 0x1A0, TRACK_STATIC = 0x1CD, TRACK_SPEED = 0x3E0;
constexpr float MAX_ROLL = 40.0f; // links per turn

// How many links the belt advanced this turn. Its offset wraps every two links, so at speed the offset alone looks like a
// smaller or even a backward step; the engine's odometer (always counting up) and its signed speed give the real one.
float belt_roll(const uint8_t* track, TrackHull& h, bool known) {
    auto rd = [&](uintptr_t o) { return *reinterpret_cast<const float*>(track + o); };
    const float offset = rd(TRACK_OFFSET), odometer = rd(TRACK_ODOMETER), pitch = rd(TRACK_PITCH), speed = rd(TRACK_SPEED);
    const float before = h.offset, way = odometer - h.odometer;
    h.offset = offset;
    h.odometer = odometer;
    if (!known || track[TRACK_STATIC] || !(pitch > 0.01f) || !(way > 0.0f) || !(way < MAX_ROLL * pitch)) return 0.0f;
    const float moved = speed < 0.0f ? -way : way;
    // Take the exact step from the offsets and only the number of wraps from the odometer.
    const float wrap = 2.0f * pitch, step = offset - before;
    const float exact = step + wrap * std::round((moved - step) / wrap);
    return std::fabs(exact - moved) < 0.25f * pitch ? exact / pitch : 0.0f; // changed direction within the turn: leave it
}

// Every link moves back along the closed path of links, so the belt runs up to its position at the end of the turn.
void roll_links(const std::vector<Mat>& links, float back, std::vector<Mat>& out) {
    const int n = static_cast<int>(links.size());
    const float whole = std::floor(back);
    const float t = back - whole;
    int k = static_cast<int>(whole) % n;
    if (k < 0) k += n;
    out.resize(links.size());
    for (int i = 0; i < n; ++i) {
        const Mat& near_link = links[(i - k + n) % n];
        const Mat& far_link = links[(i - k - 1 + 2 * n) % n];
        out[i] = t > 0.001f ? blend(far_link, near_link, 1.0f - t) : near_link;
    }
}

bool closed_path(const std::vector<Mat>& l) {
    if (l.size() < 8) return false;
    auto d2 = [](const Mat& a, const Mat& b) { const __m128 d = _mm_sub_ps(a.r[3], b.r[3]); return dot3(d, d); };
    return d2(l.back(), l.front()) < 4.0f * d2(l[0], l[1]);
}

// Track links are carried along with the gliding hull and roll around the wheels with it.
void submit_smoothed(void* pileff, uint32_t id, const Track& tr) {
    static std::vector<Mat> rolled, tmp;
    const TrackHull& h = g_hulls[id];
    const float alpha = g_alpha.load(std::memory_order_relaxed);
    const std::vector<Mat>* links = &tr.links;
    if (h.turn == tr.turn && h.roll != 0.0f && alpha < 1.0f) {
        roll_links(tr.links, (1.0f - alpha) * h.roll, rolled);
        links = &rolled;
    }
    const uint32_t n = static_cast<uint32_t>(links->size());
    const Mat& c = h.cur;
    alignas(16) float m[4][4], o[4][4] = {};
    for (int i = 0; i < 4; ++i) _mm_store_ps(m[i], c.r[i]);
    float l[3];
    for (int i = 0; i < 3; ++i) l[i] = m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2];
    if (!h.moving || h.turn != tr.turn || !(l[0] > 1e-12f) || !(l[1] > 1e-12f) || !(l[2] > 1e-12f)) {
        o_submit(pileff, id, links->data(), n, tr.phase, &tr.hull.r[3]);
        return;
    }
    const Mat b = blend(h.prev, h.cur, alpha);
    // delta = inverse(cur) * blended, for a rigid (possibly uniformly scaled) hull matrix
    Mat inv;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) o[i][j] = m[j][i] / l[j];
    for (int i = 0; i < 4; ++i) inv.r[i] = _mm_load_ps(o[i]);
    // Work relative to the hull so map-sized coordinates do not cost precision.
    tmp.resize(n);
    Mat rot = mul({{inv.r[0], inv.r[1], inv.r[2], _mm_setr_ps(0, 0, 0, 1)}}, {{b.r[0], b.r[1], b.r[2], _mm_setr_ps(0, 0, 0, 1)}});
    for (uint32_t i = 0; i < n; ++i) {
        const Mat& k = (*links)[i];
        Mat& d = tmp[i];
        for (int r = 0; r < 3; ++r) d.r[r] = xform(k.r[r], rot);
        const __m128 rel = _mm_sub_ps(k.r[3], c.r[3]); // w cancels
        d.r[3] = _mm_add_ps(xform(rel, rot), b.r[3]);
    }
    o_submit(pileff, id, tmp.data(), n, tr.phase, &b.r[3]);
}

void __fastcall Detour_Submit(void* pileff, uint32_t id, const Mat* links, uint32_t n, uint32_t phase, const __m128* pos) {
    if (!g_active.load(std::memory_order_relaxed) || !links || !n || n > 4096 || !pos) {
        o_submit(pileff, id, links, n, phase, pos);
        return;
    }
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    if (pileff != g_pileff) { g_pileff = pileff; g_tracks.clear(); g_hulls.clear(); }
    Track& tr = g_tracks[id];
    tr.links.resize(n);
    memcpy(tr.links.data(), links, static_cast<size_t>(n) * sizeof(Mat));
    tr.hull = load(pos - 3); // the caller passes the last row of the hull matrix
    tr.turn = turn;
    tr.phase = phase;
    TrackHull& h = g_hulls[id];
    if (h.turn != turn) {
        const bool known = h.turn + 1 == turn && !jumped(h.cur, tr.hull);
        h.prev = known ? h.cur : tr.hull;
        h.cur = tr.hull;
        h.turn = turn;
        h.moving = !same(h.prev, h.cur);
        const float roll = belt_roll(reinterpret_cast<const uint8_t*>(pos - 3), h, known);
        h.roll = closed_path(tr.links) ? roll : 0.0f;
    }
    submit_smoothed(pileff, id, tr);
}

// The followed unit's pose as it is drawn this frame. The camera may ask before or after the turn is simulated.
Mat follow_pose(uint32_t turn) {
    if (g_follow.turn != turn) return g_follow.cur;
    return same(g_follow.prev, g_follow.cur) ? g_follow.cur
                                             : blend(g_follow.prev, g_follow.cur, g_alpha.load(std::memory_order_relaxed));
}

uint8_t __fastcall Detour_Follow(uint8_t* cam, void* target, float dt, const Mat* pose, const void* up) {
    auto orig = reinterpret_cast<Follow_t>(g_hk_follow.trampoline);
    if (!g_active.load(std::memory_order_relaxed) || !pose || *reinterpret_cast<void**>(cam + CAM_ATTACHED) == nullptr)
        return orig(cam, target, dt, pose, up);
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    const Mat now = load(pose);
    if (g_follow.target != target || jumped(g_follow.cur, now)) {
        g_follow.prev = g_follow.cur = now;
        g_follow.turn = 0;
        g_follow.target = target;
    } else if (!same(g_follow.cur, now)) {
        if (g_follow.turn != turn) g_follow.prev = g_follow.cur;
        g_follow.cur = now;
        g_follow.turn = turn;
    }
    const Mat shown = follow_pose(turn);
    return orig(cam, target, dt, &shown, up);
}

// A trail's last point always sits on its shell.
float* trail_tip(uint8_t* eff, const TracerEntry& e) {
    if (e.trail < 0) return nullptr;
    uint8_t* type = *reinterpret_cast<uint8_t**>(eff + 0x1E8) + static_cast<size_t>(e.type) * 0x150;
    if (!type[0x14E]) return nullptr;
    const uint32_t* tr = *reinterpret_cast<uint32_t**>(type + 0x90) + static_cast<size_t>(e.trail) * 2;
    const uint32_t n = tr[1] & 0xFFFF;
    return n < 2 ? nullptr : *reinterpret_cast<float**>(type + 0x48) + (static_cast<size_t>(tr[0]) + n - 1) * 4;
}
void set_tip(float* tip, __m128 p) {
    alignas(16) float f[4];
    _mm_store_ps(f, p);
    tip[0] = f[0]; tip[1] = f[1]; tip[2] = f[2]; // [3] is the point's age
}

// Put every shell where it is between the start and end of its last step. Its streak is the path since the last frame,
// as in single-player, where every frame is a step. The simulation only writes these entries, and they are put back after
// drawing.
void place_tracers(uint8_t* eff) {
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    const float alpha = g_alpha.load(std::memory_order_relaxed);
    if (eff != g_tracer_eff) { g_tracers.clear(); g_tracer_eff = eff; }
    const uint32_t* ids = *reinterpret_cast<uint32_t**>(eff + 0x1A0);
    const uint32_t n = *reinterpret_cast<uint32_t*>(eff + 0x1AC);
    auto* entries = *reinterpret_cast<TracerEntry**>(eff + 0x1D0);
    const uint8_t* types = *reinterpret_cast<uint8_t**>(eff + 0x1E8);
    for (uint32_t i = 0; i < n; ++i) {
        TracerEntry& e = entries[ids[i]];
        const __m128 p0 = _mm_loadu_ps(reinterpret_cast<float*>(&e.p0)), p1 = _mm_loadu_ps(reinterpret_cast<float*>(&e.p1));
        const __m128 step = _mm_sub_ps(p1, p0);
        const float len2 = dot3(step, step);
        Tracer& t = g_tracers[ids[i]];
        const __m128 c0 = _mm_sub_ps(p0, t.raw0), c1 = _mm_sub_ps(p1, t.raw1);
        if (!t.drawn || dot3(c0, c0) != 0.0f || dot3(c1, c1) != 0.0f) {
            const __m128 gap = _mm_sub_ps(p0, t.raw1);
            t.drawn = t.drawn && dot3(gap, gap) < 0.25f + 0.0001f * len2; // same shell carrying on, not a ricochet
            t.raw0 = p0; t.raw1 = p1;
            t.turn = turn;
        }
        if (!(len2 > 1e-6f)) { t.head = p1; t.tail = p0; t.drawn = true; continue; }
        const float a = t.turn != turn ? 1.0f : alpha < 0.02f ? 0.02f : alpha;
        const __m128 head = _mm_add_ps(p0, _mm_mul_ps(step, _mm_set1_ps(a)));
        const bool streak = types[static_cast<size_t>(e.type) * 0x150 + 0x14C] != 0; // otherwise a mesh of fixed length
        if (!t.drawn) t.tail = p0;
        else {
            const __m128 d = _mm_sub_ps(head, t.head);
            if (dot3(d, d) > 1e-6f) t.tail = t.head; // else the picture stands still: keep the last streak
        }
        t.head = head;
        t.drawn = true;
        g_tracer_restore.push_back({&e, {p0, p1}});
        _mm_storeu_ps(reinterpret_cast<float*>(&e.p0), streak ? t.tail : _mm_sub_ps(head, step));
        _mm_storeu_ps(reinterpret_cast<float*>(&e.p1), head);
        if (float* tip = trail_tip(eff, e)) set_tip(tip, head);
    }
}

void restore_tracers() {
    for (auto& [e, p] : g_tracer_restore) {
        _mm_storeu_ps(reinterpret_cast<float*>(&e->p0), p.first);
        _mm_storeu_ps(reinterpret_cast<float*>(&e->p1), p.second);
    }
    g_tracer_restore.clear();
}

bool guarded(void (*fn)(uint8_t*), uint8_t* eff) {
    __try { fn(eff); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_enabled = false; g_active.store(false); return false; }
}

void __fastcall Detour_TracerDraw(uint8_t* eff, float dt) {
    if (g_active.load(std::memory_order_relaxed)) {
        guarded(&place_tracers, eff);
        g_tracer_turn = g_turn.load(std::memory_order_relaxed);
    }
    reinterpret_cast<TracerDraw_t>(g_hk_tracers.trampoline)(eff, dt);
    if (!g_tracer_restore.empty()) restore_tracers();
}

void draw_again(uint8_t* eff) {
    place_tracers(eff);
    reinterpret_cast<TracerDraw_t>(g_hk_tracers.trampoline)(eff, 0.0f);
}

// The shell is gone: its trail must reach the point where it ended, and the id may be used again.
void finish_tracer(uint8_t* eff, uint32_t id) {
    __try {
        const TracerEntry& e = (*reinterpret_cast<TracerEntry**>(eff + 0x1D0))[id];
        if (float* tip = trail_tip(eff, e)) set_tip(tip, _mm_loadu_ps(reinterpret_cast<const float*>(&e.p1)));
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_enabled = false; g_active.store(false); }
}
void __fastcall Detour_TracerRemove(uint8_t* eff, uint32_t id) {
    if (eff == g_tracer_eff && g_tracers.erase(id) && g_active.load(std::memory_order_relaxed)) finish_tracer(eff, id);
    o_tracer_remove(eff, id);
}

// Records with their own matrix (weapons in soldiers' hands): the simulation places them once per turn and only the renderer
// reads them. Draw them between their last two places, and put the real one back before the next turn.
struct Placed { Mat prev, cur, shown; uint32_t turn = 0; };
std::unordered_map<uint32_t, Placed> g_placed; // by record
uint8_t* g_cplx = nullptr;
std::mutex g_placed_mtx;

uint8_t* record_of(uint8_t* cplx, uint32_t idx) {
    return *reinterpret_cast<uint8_t**>(cplx + CPLX_RECORDS) + static_cast<size_t>(idx) * RECORD_STRIDE;
}

void __fastcall Detour_Place(uint8_t* cplx, uint32_t idx, const Mat* m) {
    if (!g_active.load(std::memory_order_relaxed) || !m) { o_place(cplx, idx, m); return; }
    std::lock_guard<std::mutex> lk(g_placed_mtx);
    if (cplx != g_cplx) { g_cplx = cplx; g_placed.clear(); }
    const Mat now = load(m);
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    Placed& p = g_placed[idx];
    if (p.turn != turn) p.prev = p.turn + 1 == turn ? p.cur : now;
    if (jumped(p.prev, now)) p.prev = now;
    p.cur = now;
    p.turn = turn;
    p.shown = same(p.prev, now) ? now : blend(p.prev, now, g_alpha.load(std::memory_order_relaxed));
    o_place(cplx, idx, &p.shown);
}

// `real`: put back what the simulation wrote. A record holding anything but our last pose was reused: leave it alone.
void show_placed_locked(bool real) {
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    const float alpha = g_alpha.load(std::memory_order_relaxed);
    __try {
        for (auto it = g_placed.begin(); it != g_placed.end();) {
            Placed& p = it->second;
            uint8_t* rec = record_of(g_cplx, it->first);
            if (memcmp(rec, &p.shown, sizeof(Mat)) != 0 || p.turn + 1 < turn) { it = g_placed.erase(it); continue; }
            if (!same(p.prev, p.cur)) {
                p.shown = real ? p.cur : blend(p.prev, p.cur, alpha);
                store(rec, p.shown);
            }
            ++it;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_enabled = false; g_active.store(false); }
}

void show_placed(bool real) {
    std::lock_guard<std::mutex> lk(g_placed_mtx);
    if (!g_placed.empty()) show_placed_locked(real);
}

double now_s() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / g_freq;
}

void grow_history() {
    uint8_t* gobj = g_gobj.load(std::memory_order_relaxed);
    if (!gobj) return;
    const uint32_t cap = *reinterpret_cast<uint32_t*>(gobj + OFF_WORLD_CAP);
    if (cap <= g_hist_n.load() || cap > (1u << 20)) return;
    g_hist_n.store(0, std::memory_order_release); // no worker is drawing between frames
    g_hist.reset(new Hist[cap]);
    g_hist_n.store(cap, std::memory_order_release);
    LOG_INFO("Unit smoothing: history for %u poses", cap);
}

} // namespace

bool active() { return g_active.load(std::memory_order_relaxed); }

void on_frame(bool lockstep, bool had_turn) {
    if (!g_installed) return;
    const bool on = lockstep && g_enabled;
    if (had_turn || !on) show_placed(true);
    if (on != g_active.load()) {
        g_active.store(on);
        g_turn.fetch_add(2); // forget poses from before
        g_placed.clear();
        g_tracks.clear();
        g_tracers.clear();
        g_turn_start = 0.0;
    }
    if (!on) return;
    grow_history();
    const double now = now_s();
    const double frame = now - g_last_frame;
    g_last_frame = now;
    if (had_turn) {
        g_turn.fetch_add(1);
        g_tracks.clear();
        const double gap = now - g_last_pop;
        g_last_pop = now;
        if (gap > 0.01 && gap < 0.25) g_period += (gap - g_period) * 0.05;
        // Turns are only noticed on the next frame, so follow their steady rhythm rather than the frame that saw them.
        const double predicted = g_turn_start + g_period, err = now - predicted;
        g_turn_start = std::fabs(err) > g_period * 0.6 ? now : predicted + err * 0.15;
    }
    double a = (now - g_turn_start + 0.5 * (frame < 0.05 ? frame : 0.05)) / g_period;
    g_alpha.store(static_cast<float>(a < 0.0 ? 0.0 : a > 1.0 ? 1.0 : a));
    if (!had_turn) show_placed(false);

    if (g_stats) {
        static double next = 0.0; static uint32_t frames = 0; static double worst = 0.0;
        ++frames;
        if (frame > worst && frame < 1.0) worst = frame;
        if (next == 0.0) next = now + 5.0;
        if (now >= next) {
            const double fps = frames / (now - next + 5.0);
            LOG_INFO("SMOOTH fps=%.1f worst=%.1fms period=%.1fms bones/frame=%u blended=%u snaps=%u late=%u cost=%.0f kcycles/frame tracks=%zu",
                     fps, worst * 1e3, g_period * 1e3, n_bones.exchange(0) / frames, n_blend.exchange(0) / frames,
                     n_snap.exchange(0), n_late.exchange(0), n_ticks.exchange(0) / 1e3 / frames, g_hulls.size());
            frames = 0; worst = 0.0; next = now + 5.0;
        }
    }
}

void before_camera_tick(void* camera) {
    if (!g_active.load(std::memory_order_relaxed) || !camera) return;
    auto* cam = static_cast<uint8_t*>(camera);
    if (*reinterpret_cast<void**>(cam + CAM_ATTACHED) == nullptr) { g_follow.target = nullptr; return; }
    const uint32_t turn = g_turn.load(std::memory_order_relaxed);
    if (!g_follow.target || g_follow.turn != turn) return;
    // The unit reports, and the eye is recomputed from it, only on turns. In between, carry the eye along with the
    // target; if the player is turning the camera the engine recomputes the eye from the stored target anyway.
    const Mat shown = follow_pose(turn);
    float* eye = reinterpret_cast<float*>(cam + CAM_EYE);
    const __m128 moved = _mm_sub_ps(shown.r[3], _mm_loadu_ps(reinterpret_cast<float*>(cam + CAM_TARGET + 0x30)));
    _mm_storeu_ps(eye, _mm_add_ps(_mm_loadu_ps(eye), moved)); // both w are 1, so w is unchanged
    if (cam[CAM_POS_ONLY]) _mm_storeu_ps(reinterpret_cast<float*>(cam + CAM_TARGET + 0x30), shown.r[3]);
    else store(cam + CAM_TARGET, shown);
}

void resubmit_tracks(void* pileff) {
    if (pileff != g_pileff) return;
    for (const auto& [id, tr] : g_tracks) submit_smoothed(pileff, id, tr);
}

// The engine rebuilds its tracer draw list only on turns. With no time passed this just builds it again.
void redraw_tracers() {
    if (!g_active.load(std::memory_order_relaxed) || !g_tracer_eff || g_tracers.empty() ||
        g_tracer_turn != g_turn.load(std::memory_order_relaxed)) return;
    guarded(&draw_again, g_tracer_eff);
    restore_tracers();
}

void install(uintptr_t basic_render, uintptr_t adv_render, uintptr_t adv_game, uintptr_t basic_game) {
    if (g_installed || !basic_render || !adv_render || !adv_game || !basic_game) return;
    char env[8] = {};
    g_enabled = GetPrivateProfileIntA("ui", "smooth_units", 1, ".\\gtmf_coop.ini") != 0;
    if (GetEnvironmentVariableA("GTMF_COOP_SMOOTH", env, sizeof(env)) > 0) g_enabled = env[0] != '0';
    g_stats = GetEnvironmentVariableA("GTMF_COOP_SMOOTH_STATS", env, sizeof(env)) > 0;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = static_cast<double>(f.QuadPart);

    auto* gv = reinterpret_cast<uintptr_t*>(basic_render + GOBJ_VTABLE);
    auto* pv = reinterpret_cast<uintptr_t*>(adv_game + PILEFF_VTABLE);
    // mov [rsp+8],rbx / mov [rsp+10h],rsi / push rdi / sub rsp,30h
    static const uint8_t kFollow[15] = {0x48,0x89,0x5C,0x24,0x08, 0x48,0x89,0x74,0x24,0x10, 0x57, 0x48,0x83,0xEC,0x30};
    // mov rax,rsp / push rbp / push rbx / lea rbp,[rax-98h] / sub rsp,188h
    static const uint8_t kTracers[19] = {0x48,0x8B,0xC4, 0x55, 0x53, 0x48,0x8D,0xA8,0x68,0xFF,0xFF,0xFF, 0x48,0x81,0xEC,0x88,0x01,0x00,0x00};
    // test r8,r8 / je: "no links". Without this a table base that is one entry off lets a neighbouring getter pass.
    static const uint8_t kSubmit[5] = {0x4D,0x85,0xC0, 0x0F,0x84};
    auto* tv = reinterpret_cast<uintptr_t*>(adv_game + TRACER_VTABLE);
    auto* sv = reinterpret_cast<uintptr_t*>(adv_render + CPLX_VTABLE);
    if (memcmp(reinterpret_cast<void*>(adv_game + TRACER_DRAW_FN), kTracers, sizeof(kTracers)) != 0 ||
        tv[TRACER_VT_REMOVE / 8] != adv_game + TRACER_REMOVE_FN ||
        memcmp(reinterpret_cast<void*>(basic_game + CAM_FOLLOW_FN), kFollow, sizeof(kFollow)) != 0 ||
        gv[GOBJ_VT_NODE / 8] != basic_render + GOBJ_NODE_FN || gv[GOBJ_VT_BONES / 8] != basic_render + GOBJ_BONES_FN ||
        gv[GOBJ_VT_WORLD / 8] != basic_render + GOBJ_WORLD_FN ||
        sv[CPLX_VT_PLACE / 8] != adv_render + CPLX_PLACE_FN ||
        pv[PILEFF_VT_SUBMIT / 8] != adv_game + PILEFF_SUBMIT_FN ||
        memcmp(reinterpret_cast<void*>(adv_game + PILEFF_SUBMIT_FN), kSubmit, sizeof(kSubmit)) != 0) {
        LOG_WARN("Unit smoothing disabled: unknown game build or a function already hooked by another mod");
        return;
    }
    g_scene_lo = adv_render + SCENE_LO;
    g_scene_hi = adv_render + SCENE_HI;
    const bool ok =
        hook::install_inline(g_hk_follow, reinterpret_cast<void*>(basic_game + CAM_FOLLOW_FN), reinterpret_cast<void*>(&Detour_Follow), 15) &&
        hook::install_inline(g_hk_tracers, reinterpret_cast<void*>(adv_game + TRACER_DRAW_FN), reinterpret_cast<void*>(&Detour_TracerDraw), 19) &&
        hook::swap_vtable_slot(tv, TRACER_VT_REMOVE, reinterpret_cast<void*>(&Detour_TracerRemove), reinterpret_cast<void**>(&o_tracer_remove), true) &&
        hook::swap_vtable_slot(gv, GOBJ_VT_NODE, reinterpret_cast<void*>(&Detour_Node), reinterpret_cast<void**>(&o_node), true) &&
        hook::swap_vtable_slot(gv, GOBJ_VT_BONES, reinterpret_cast<void*>(&Detour_Bones), reinterpret_cast<void**>(&o_bones), true) &&
        hook::swap_vtable_slot(gv, GOBJ_VT_WORLD, reinterpret_cast<void*>(&Detour_World), reinterpret_cast<void**>(&o_world), true) &&
        hook::swap_vtable_slot(sv, CPLX_VT_PLACE, reinterpret_cast<void*>(&Detour_Place), reinterpret_cast<void**>(&o_place), true) &&
        hook::swap_vtable_slot(pv, PILEFF_VT_SUBMIT, reinterpret_cast<void*>(&Detour_Submit), reinterpret_cast<void**>(&o_submit), true);
    g_marks_ret = adv_game + MARKS_RET;
    g_installed = ok;
    LOG_INFO("Unit smoothing: hooks %s, %s", ok ? "installed" : "FAILED", g_enabled ? "on" : "off");
}

} // namespace gtmf::smooth_units
