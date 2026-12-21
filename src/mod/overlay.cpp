#include "overlay.h"
#include "lockstep.h"
#include "engine_hooks.h"
#include "../common/hook.h"
#include "../common/log.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <mutex>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace gtmf::overlay {

namespace {

// Minimal crisp 5x7 ASCII bitmap font (chars 32..126)
static const uint8_t FONT5X7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},{0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F},{0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},{0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},{0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08},{0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},{0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},{0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x10,0x08,0x08,0x10,0x08}
};

struct Vertex2D {
    float x, y;
    float r, g, b, a;
};

constexpr size_t MAX_VERTS = 16384;

const char* g_hlsl = R"(
struct VSIn {
    float2 pos : POSITION;
    float4 col : COLOR;
};
struct PSIn {
    float4 pos : SV_POSITION;
    float4 col : COLOR;
};
PSIn VSMain(VSIn v) {
    PSIn o;
    o.pos = float4(v.pos, 0.0, 1.0);
    o.col = v.col;
    return o;
}
float4 PSMain(PSIn i) : SV_TARGET {
    return i.col;
}
)";

using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffers_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

Present_t g_orig_present = nullptr;
ResizeBuffers_t g_orig_resize = nullptr;

ID3D11Device*           g_dev = nullptr;
ID3D11DeviceContext*    g_ctx = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
ID3D11VertexShader*     g_vs  = nullptr;
ID3D11PixelShader*      g_ps  = nullptr;
ID3D11InputLayout*      g_il  = nullptr;
ID3D11Buffer*           g_vb  = nullptr;
ID3D11BlendState*       g_bs  = nullptr;
ID3D11RasterizerState*  g_rs  = nullptr;
ID3D11DepthStencilState* g_ds = nullptr;

std::vector<Vertex2D>   g_verts;
std::atomic<bool>       g_visible{true};
bool                    g_f8_prev = false;
bool                    g_f9_prev = false;
bool                    g_f10_prev = false;
bool                    g_speed_prev = false;
bool                    g_user_toggled_hud = false;
uint16_t                g_speed_idx = 1; // 0=50, 1=100, 2=200

HWND                    g_subclassed_hwnd = nullptr;
WNDPROC                 g_orig_wndproc = nullptr;
bool                    g_winpos_applied = false;
std::mutex              g_hwnd_mtx;

LRESULT CALLBACK Detour_GameWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Keep simulation & rendering alive when unfocused/alt-tabbed in Co-op!
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (snap.bridge_connected) {
        if (msg == WM_ACTIVATEAPP && wp == FALSE) return 0;
        if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) return 0;
    }
    return CallWindowProcA(g_orig_wndproc, hwnd, msg, wp, lp);
}

void ensure_window_hooks(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    std::lock_guard<std::mutex> lk(g_hwnd_mtx);
    engine::set_game_hwnd(hwnd);
    if (g_subclassed_hwnd != hwnd) {
        g_orig_wndproc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrA(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Detour_GameWndProc)));
        g_subclassed_hwnd = hwnd;
        LOG_INFO("Subclassed game HWND=%p to prevent unfocused pause in Co-op", hwnd);
        // If another window already stole focus during startup before we subclassed,
        // wake up the engine's activation flag without stealing desktop foreground focus!
        auto snap = coop::LockstepManager::instance().get_hud_snapshot();
        if (snap.bridge_connected && GetForegroundWindow() != hwnd) {
            PostMessageA(hwnd, WM_ACTIVATEAPP, TRUE, 0);
        }
    }
    if (!g_winpos_applied) {
        g_winpos_applied = true;
        char buf[64] = {};
        if (GetEnvironmentVariableA("GTMF_COOP_WINPOS", buf, sizeof(buf)) > 0) {
            int x = 0, y = 0, w = 1280, h = 720;
            if (sscanf(buf, "%d,%d,%d,%d", &x, &y, &w, &h) == 4 && w >= 640 && h >= 480) {
                LONG style = GetWindowLongA(hwnd, GWL_STYLE);
                style = (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE | WS_BORDER;
                SetWindowLongA(hwnd, GWL_STYLE, style);
                SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
                LOG_INFO("Applied GTMF_COOP_WINPOS=%d,%d,%d,%d to HWND=%p", x, y, w, h, hwnd);
            }
        }
    }
}

void release_rtv() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

void release_all_d3d() {
    release_rtv();
    if (g_ds)  { g_ds->Release(); g_ds = nullptr; }
    if (g_rs)  { g_rs->Release(); g_rs = nullptr; }
    if (g_bs)  { g_bs->Release(); g_bs = nullptr; }
    if (g_vb)  { g_vb->Release(); g_vb = nullptr; }
    if (g_il)  { g_il->Release(); g_il = nullptr; }
    if (g_ps)  { g_ps->Release(); g_ps = nullptr; }
    if (g_vs)  { g_vs->Release(); g_vs = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_dev) { g_dev->Release(); g_dev = nullptr; }
}

bool ensure_d3d_resources(IDXGISwapChain* sc) {
    if (!g_dev) {
        if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_dev))) || !g_dev) {
            return false;
        }
        g_dev->GetImmediateContext(&g_ctx);

        ID3DBlob* vs_blob = nullptr;
        ID3DBlob* ps_blob = nullptr;
        if (FAILED(D3DCompile(g_hlsl, strlen(g_hlsl), nullptr, nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vs_blob, nullptr)) ||
            FAILED(D3DCompile(g_hlsl, strlen(g_hlsl), nullptr, nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &ps_blob, nullptr))) {
            if (vs_blob) vs_blob->Release();
            if (ps_blob) ps_blob->Release();
            release_all_d3d();
            return false;
        }
        g_dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &g_vs);
        g_dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &g_ps);

        D3D11_INPUT_ELEMENT_DESC ied[2] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        g_dev->CreateInputLayout(ied, 2, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &g_il);
        vs_blob->Release();
        ps_blob->Release();

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = static_cast<UINT>(MAX_VERTS * sizeof(Vertex2D));
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        g_dev->CreateBuffer(&bd, nullptr, &g_vb);

        D3D11_BLEND_DESC bld{};
        bld.RenderTarget[0].BlendEnable = TRUE;
        bld.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_dev->CreateBlendState(&bld, &g_bs);

        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode = D3D11_FILL_SOLID;
        rsd.CullMode = D3D11_CULL_NONE;
        rsd.DepthClipEnable = FALSE;
        g_dev->CreateRasterizerState(&rsd, &g_rs);

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        dsd.StencilEnable = FALSE;
        g_dev->CreateDepthStencilState(&dsd, &g_ds);
    }

    if (!g_rtv) {
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) && bb) {
            g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv);
            bb->Release();
        }
    }
    return g_rtv && g_vs && g_ps && g_il && g_vb && g_bs;
}

void push_rect(float x, float y, float w, float h, float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 6 > MAX_VERTS) return;
    float x0 = (x / sw) * 2.0f - 1.0f;
    float y0 = 1.0f - (y / sh) * 2.0f;
    float x1 = ((x + w) / sw) * 2.0f - 1.0f;
    float y1 = 1.0f - ((y + h) / sh) * 2.0f;
    g_verts.push_back({x0, y0, r, g, b, a});
    g_verts.push_back({x1, y0, r, g, b, a});
    g_verts.push_back({x1, y1, r, g, b, a});
    g_verts.push_back({x0, y0, r, g, b, a});
    g_verts.push_back({x1, y1, r, g, b, a});
    g_verts.push_back({x0, y1, r, g, b, a});
}

void push_text(float x, float y, float scale, const char* txt, float r, float g, float b, float a, float sw, float sh) {
    float cx = x;
    for (const char* p = txt; *p; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 32 && c <= 126) {
            const uint8_t* cols = FONT5X7[c - 32];
            for (int col = 0; col < 5; ++col) {
                uint8_t bits = cols[col];
                for (int row = 0; row < 7; ++row) {
                    if (bits & (1u << row)) {
                        push_rect(cx + col * scale, y + row * scale, scale, scale, r, g, b, a, sw, sh);
                    }
                }
            }
        }
        cx += 6.0f * scale;
    }
}

void poll_hotkeys(const coop::HudSnapshot& snap) {
    // Only process hotkeys for the currently focused window (critical for 1-PC 2-instance testing!)
    if (g_subclassed_hwnd && GetForegroundWindow() != g_subclassed_hwnd) {
        g_f8_prev = g_f9_prev = g_f10_prev = g_speed_prev = false;
        return;
    }
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool f8   = (GetAsyncKeyState(VK_F8)  & 0x8000) != 0;
    bool f9   = (GetAsyncKeyState(VK_F9)  & 0x8000) != 0;
    bool f10  = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    // Note: bare F11 is GTMF's own default Pause key (do_pause), so use Ctrl+F10 for Co-op speed!
    bool spd_key = ctrl && f10;
    bool pause_key = !ctrl && f10;

    if (f8 && !g_f8_prev && snap.lockstep_active && !snap.battle_started) {
        coop::LockstepManager::instance().request_deploy_ready();
    }
    if (f9 && !g_f9_prev) {
        g_user_toggled_hud = true;
        g_visible.store(!g_visible.load());
    }
    if (pause_key && !g_f10_prev && snap.lockstep_active) {
        coop::LockstepManager::instance().request_pause_toggle();
    }
    if (spd_key && !g_speed_prev && snap.lockstep_active) {
        static const uint16_t speeds[3] = {50, 100, 200};
        if (snap.speed_x100 <= 60) g_speed_idx = 0;
        else if (snap.speed_x100 <= 140) g_speed_idx = 1;
        else g_speed_idx = 2;
        g_speed_idx = (g_speed_idx + 1) % 3;
        coop::LockstepManager::instance().request_speed_set(speeds[g_speed_idx]);
    }
    g_f8_prev = f8;
    g_f9_prev = f9;
    g_f10_prev = pause_key;
    g_speed_prev = spd_key;
}

void render_hud(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    ensure_window_hooks(desc.OutputWindow);
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    poll_hotkeys(snap);
    if (!g_visible.load()) return;
    if (!ensure_d3d_resources(sc)) return;

    float sw = static_cast<float>(desc.BufferDesc.Width  ? desc.BufferDesc.Width  : 1280);
    float sh = static_cast<float>(desc.BufferDesc.Height ? desc.BufferDesc.Height : 720);

    // Stay invisible in offline Single-Player unless the user explicitly toggles F9
    if (!snap.bridge_connected && !g_user_toggled_hud) return;

    bool show_deploy_bar = snap.lockstep_active && !snap.battle_started && !snap.desync_detected;

    g_verts.clear();
    // Position cleanly below the game's top tactical toolbar (never overlapping icons)
    float px = 12.0f;
    float py = (sh * 0.105f > 56.0f) ? (sh * 0.105f) : 56.0f;
    float pw = 516.0f;
    float ph = (snap.desync_detected || show_deploy_bar) ? 102.0f : 76.0f;

    // Subtle drop shadow + dark military slate card + olive/brass header accent
    push_rect(px + 3.0f, py + 3.0f, pw, ph, 0.0f, 0.0f, 0.0f, 0.45f, sw, sh);
    push_rect(px, py, pw, ph, 0.07f, 0.09f, 0.08f, 0.88f, sw, sh);
    push_rect(px, py, pw, 2.0f, 0.56f, 0.64f, 0.44f, 0.95f, sw, sh);
    push_rect(px, py + ph - 1.0f, pw, 1.0f, 0.35f, 0.40f, 0.30f, 0.85f, sw, sh);
    push_rect(px, py, 1.0f, ph, 0.35f, 0.40f, 0.30f, 0.85f, sw, sh);
    push_rect(px + pw - 1.0f, py, 1.0f, ph, 0.35f, 0.40f, 0.30f, 0.85f, sw, sh);

    // Status LED
    float lr = 0.90f, lg = 0.68f, lb = 0.22f; // amber = waiting
    if (snap.desync_detected)        { lr = 0.96f; lg = 0.20f; lb = 0.20f; }
    else if (snap.lockstep_active)   { lr = 0.26f; lg = 0.90f; lb = 0.38f; }
    else if (!snap.bridge_connected) { lr = 0.55f; lg = 0.55f; lb = 0.55f; }
    push_rect(px + 12.0f, py + 12.0f, 10.0f, 10.0f, lr, lg, lb, 1.0f, sw, sh);

    char line1[128], line2[128], line3[128], line4[128];
    snprintf(line1, sizeof(line1), "GTMF CO-OP [%s]  %s",
             snap.bridge_connected ? (snap.is_host ? "HOST" : "CLIENT") : "SP/OFFLINE",
             snap.status_line.c_str());
    snprintf(line2, sizeof(line2), "PEER:%s  RTT:%ums  TURN:%u  SPD:%.1fx %s",
             snap.peer_connected ? (snap.peer_name.empty() ? "LINKED" : snap.peer_name.c_str()) : "NONE",
             snap.rtt_ms, snap.current_turn, snap.speed_x100 / 100.0f,
             snap.paused ? "[PAUSED]" : (snap.stalled ? "[SYNCING]" : ""));
    snprintf(line3, sizeof(line3), "SEED:%08X  DT1:%08X  ORD:%u/%u  [F9 HUD  F10 PAUSE  ^F10 SPD]",
             snap.battle_seed, snap.last_dt1_hash, snap.orders_sent, snap.orders_executed);

    push_text(px + 28.0f, py + 10.0f, 1.45f, line1, 0.95f, 0.97f, 0.91f, 1.0f, sw, sh);
    push_text(px + 12.0f, py + 32.0f, 1.25f, line2, 0.80f, 0.86f, 0.76f, 1.0f, sw, sh);
    push_text(px + 12.0f, py + 52.0f, 1.15f, line3, 0.64f, 0.72f, 0.60f, 1.0f, sw, sh);

    if (snap.desync_detected) {
        push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.58f, 0.08f, 0.08f, 0.96f, sw, sh);
        snprintf(line4, sizeof(line4), "DESYNC T%u  HOST:%08X  CLIENT:%08X",
                 snap.desync_turn, snap.desync_host_hash, snap.desync_client_hash);
        push_text(px + 14.0f, py + 77.0f, 1.35f, line4, 1.0f, 0.94f, 0.94f, 1.0f, sw, sh);
    } else if (show_deploy_bar) {
        bool host_rdy   = snap.is_host ? snap.local_deploy_ready : snap.peer_deploy_ready;
        bool client_rdy = snap.is_host ? snap.peer_deploy_ready  : snap.local_deploy_ready;
        float br = snap.local_deploy_ready ? 0.14f : 0.24f;
        float bg = snap.local_deploy_ready ? 0.34f : 0.22f;
        float bb = snap.local_deploy_ready ? 0.16f : 0.10f;
        push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, br, bg, bb, 0.94f, sw, sh);
        snprintf(line4, sizeof(line4), "DEPLOY: HOST[%s]  CLIENT[%s]   [F8 %s]",
                 host_rdy ? "READY" : "WAIT",
                 client_rdy ? "READY" : "WAIT",
                 snap.local_deploy_ready ? "UNREADY" : "READY UP");
        push_text(px + 14.0f, py + 77.0f, 1.25f, line4, 0.96f, 0.96f, 0.88f, 1.0f, sw, sh);
    }

    if (g_verts.empty()) return;

    // Upload vertices
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, g_verts.data(), g_verts.size() * sizeof(Vertex2D));
    g_ctx->Unmap(g_vb, 0);

    // Save critical D3D11 state so we never corrupt the game's render pipeline
    ID3D11RenderTargetView* prev_rtv = nullptr;
    ID3D11DepthStencilView* prev_dsv = nullptr;
    g_ctx->OMGetRenderTargets(1, &prev_rtv, &prev_dsv);

    D3D11_VIEWPORT prev_vp{};
    UINT num_vp = 1;
    g_ctx->RSGetViewports(&num_vp, &prev_vp);

    ID3D11BlendState* prev_bs = nullptr;
    FLOAT prev_bf[4] = {};
    UINT prev_sm = 0;
    g_ctx->OMGetBlendState(&prev_bs, prev_bf, &prev_sm);

    ID3D11DepthStencilState* prev_ds = nullptr;
    UINT prev_sr = 0;
    g_ctx->OMGetDepthStencilState(&prev_ds, &prev_sr);

    ID3D11RasterizerState* prev_rs = nullptr;
    g_ctx->RSGetState(&prev_rs);

    ID3D11VertexShader* prev_vs = nullptr;
    ID3D11PixelShader*  prev_ps = nullptr;
    ID3D11InputLayout*  prev_il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY prev_topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    g_ctx->VSGetShader(&prev_vs, nullptr, nullptr);
    g_ctx->PSGetShader(&prev_ps, nullptr, nullptr);
    g_ctx->IAGetInputLayout(&prev_il);
    g_ctx->IAGetPrimitiveTopology(&prev_topo);

    // Draw overlay
    D3D11_VIEWPORT vp{0.0f, 0.0f, sw, sh, 0.0f, 1.0f};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    FLOAT bf[4] = {0, 0, 0, 0};
    g_ctx->OMSetBlendState(g_bs, bf, 0xFFFFFFFF);
    g_ctx->OMSetDepthStencilState(g_ds, 0);
    g_ctx->RSSetState(g_rs);

    UINT stride = sizeof(Vertex2D), offset = 0;
    g_ctx->IASetInputLayout(g_il);
    g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &offset);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->Draw(static_cast<UINT>(g_verts.size()), 0);

    // Restore D3D11 state
    g_ctx->OMSetRenderTargets(1, &prev_rtv, prev_dsv);
    if (prev_rtv) prev_rtv->Release();
    if (prev_dsv) prev_dsv->Release();
    if (num_vp > 0) g_ctx->RSSetViewports(1, &prev_vp);
    g_ctx->OMSetBlendState(prev_bs, prev_bf, prev_sm);
    if (prev_bs) prev_bs->Release();
    g_ctx->OMSetDepthStencilState(prev_ds, prev_sr);
    if (prev_ds) prev_ds->Release();
    g_ctx->RSSetState(prev_rs);
    if (prev_rs) prev_rs->Release();
    g_ctx->VSSetShader(prev_vs, nullptr, 0);
    if (prev_vs) prev_vs->Release();
    g_ctx->PSSetShader(prev_ps, nullptr, 0);
    if (prev_ps) prev_ps->Release();
    g_ctx->IASetInputLayout(prev_il);
    if (prev_il) prev_il->Release();
    g_ctx->IASetPrimitiveTopology(prev_topo);
}

HRESULT STDMETHODCALLTYPE Detour_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    render_hud(sc);
    return g_orig_present(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE Detour_ResizeBuffers(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    release_rtv();
    return g_orig_resize(sc, count, w, h, fmt, flags);
}

} // namespace

bool init() {
    // Create a hidden dummy window + D3D11 swapchain to locate IDXGISwapChain vtable safely
    WNDCLASSEXA wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "GTMF_Coop_DummyD3D";
    RegisterClassExA(&wc);
    HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
                                0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return false;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
        D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);

    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        // IDXGISwapChain::Present is vtable slot 8 (offset 0x40); ResizeBuffers is slot 13 (offset 0x68)
        ok = hook::swap_vtable_slot(sc, 8 * sizeof(void*),
                                    reinterpret_cast<void*>(&Detour_Present),
                                    reinterpret_cast<void**>(&g_orig_present));
        hook::swap_vtable_slot(sc, 13 * sizeof(void*),
                               reinterpret_cast<void*>(&Detour_ResizeBuffers),
                               reinterpret_cast<void**>(&g_orig_resize));
        sc->Release();
        if (ctx) ctx->Release();
        if (dev) dev->Release();
        LOG_INFO("D3D11 overlay Present hook installed: %s", ok ? "OK" : "FAILED");
    } else {
        LOG_WARN("D3D11CreateDeviceAndSwapChain dummy failed: 0x%08lX", hr);
    }

    DestroyWindow(hwnd);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);
    return ok;
}

void ensure_hwnd_subclassed_early() {
    if (g_subclassed_hwnd) return;
    struct FindCtx { DWORD pid; HWND found; } ctx{GetCurrentProcessId(), nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<FindCtx*>(lp);
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid != c->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) != nullptr) return TRUE;
        char cls[64] = {};
        GetClassNameA(h, cls, sizeof(cls));
        if (strcmp(cls, "GTMF_Coop_DummyD3D") == 0) return TRUE;
        RECT rc{};
        GetWindowRect(h, &rc);
        if ((rc.right - rc.left) >= 300 && (rc.bottom - rc.top) >= 200) {
            c->found = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.found) {
        ensure_window_hooks(ctx.found);
    }
}

void shutdown() {
    release_all_d3d();
}

} // namespace gtmf::overlay
