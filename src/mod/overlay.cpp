#include "overlay.h"
#include "lockstep.h"
#include "engine_hooks.h"
#include "../common/hook.h"
#include "../common/log.h"

#include <windows.h>
#include <commctrl.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <atomic>
#include <mutex>

#pragma comment(lib, "comctl32.lib")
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

constexpr size_t MAX_VERTS = 65536;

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

constexpr UINT_PTR COOP_SUBCLASS_ID = 0x47544D50ULL;

HWND                    g_subclassed_hwnd = nullptr;
std::mutex              g_hwnd_mtx;

LRESULT CALLBACK Detour_GameSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR) {
    thread_local int tl_depth = 0;
    if (tl_depth > 12) {
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    struct DepthGuard {
        int& d;
        DepthGuard(int& v) : d(v) { ++d; }
        ~DepthGuard() { --d; }
    } guard(tl_depth);

    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &Detour_GameSubclassProc, uid);
        std::lock_guard<std::mutex> lk(g_hwnd_mtx);
        if (g_subclassed_hwnd == hwnd) g_subclassed_hwnd = nullptr;
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    // Keep simulation & rendering alive when unfocused/alt-tabbed in Co-op,
    // drop background WM_INPUT so only the focused window takes player input,
    // and swallow Alt+Mouse clicks used for Co-op Tactical Pings so they never
    // accidentally move/deselect units or trigger local deployment actions!
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    if (snap.bridge_connected) {
        if (msg == WM_ACTIVATEAPP && wp == FALSE) return 0;
        if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) return 0;
        if (msg == WM_INPUT && engine::get_real_foreground_window() != hwnd) return 0;
        if (snap.lockstep_active && (GetKeyState(VK_MENU) & 0x8000) != 0) {
            switch (msg) {
                case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
                case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
                case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
                    return 0;
                default: break;
            }
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void ensure_window_hooks(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    engine::set_game_hwnd(hwnd);

    // SetWindowSubclass is ONLY thread-safe on the thread that owns hwnd (main UI thread)!
    // Calling SetWindowLongPtrA from a worker thread or mixing ANSI/Unicode thunks with
    // Steam Overlay (gameoverlayrenderer64.dll) causes a 0xC00000FD stack overflow.
    DWORD owner_tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (owner_tid != GetCurrentThreadId()) return;

    std::lock_guard<std::mutex> lk(g_hwnd_mtx);
    if (g_subclassed_hwnd != hwnd) {
        if (g_subclassed_hwnd && IsWindow(g_subclassed_hwnd) &&
            GetWindowThreadProcessId(g_subclassed_hwnd, nullptr) == GetCurrentThreadId()) {
            RemoveWindowSubclass(g_subclassed_hwnd, &Detour_GameSubclassProc, COOP_SUBCLASS_ID);
        }
        if (SetWindowSubclass(hwnd, &Detour_GameSubclassProc, COOP_SUBCLASS_ID, 0)) {
            g_subclassed_hwnd = hwnd;
            LOG_INFO("Installed overlay-safe SetWindowSubclass on HWND=%p (TID=%lu)", hwnd, owner_tid);
            auto snap = coop::LockstepManager::instance().get_hud_snapshot();
            if (snap.bridge_connected && engine::get_real_foreground_window() != hwnd) {
                PostMessageA(hwnd, WM_ACTIVATEAPP, TRUE, 0);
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

void push_tri(float x0, float y0, float x1, float y1, float x2, float y2,
              float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 3 > MAX_VERTS) return;
    auto nx = [&](float x) { return (x / sw) * 2.0f - 1.0f; };
    auto ny = [&](float y) { return 1.0f - (y / sh) * 2.0f; };
    g_verts.push_back({nx(x0), ny(y0), r, g, b, a});
    g_verts.push_back({nx(x1), ny(y1), r, g, b, a});
    g_verts.push_back({nx(x2), ny(y2), r, g, b, a});
}

void push_line(float x0, float y0, float x1, float y1, float thick,
               float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 6 > MAX_VERTS) return;
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx*dx + dy*dy);
    if (len < 0.001f) return;
    float px = (-dy / len) * (thick * 0.5f);
    float py = ( dx / len) * (thick * 0.5f);
    push_tri(x0 + px, y0 + py, x1 + px, y1 + py, x1 - px, y1 - py, r, g, b, a, sw, sh);
    push_tri(x0 + px, y0 + py, x1 - px, y1 - py, x0 - px, y0 - py, r, g, b, a, sw, sh);
}

void push_ring(float cx, float cy, float radius, float thick, int segs,
               float r, float g, float b, float a, float sw, float sh) {
    constexpr float TWO_PI = 6.283185307f;
    float r_in = radius - thick * 0.5f;
    float r_out = radius + thick * 0.5f;
    if (r_in < 0.5f) r_in = 0.5f;
    for (int i = 0; i < segs; ++i) {
        float a0 = (static_cast<float>(i) / segs) * TWO_PI;
        float a1 = (static_cast<float>(i + 1) / segs) * TWO_PI;
        float c0 = cosf(a0), s0 = sinf(a0);
        float c1 = cosf(a1), s1 = sinf(a1);
        push_tri(cx + c0*r_in,  cy + s0*r_in,
                 cx + c0*r_out, cy + s0*r_out,
                 cx + c1*r_out, cy + s1*r_out, r, g, b, a, sw, sh);
        push_tri(cx + c0*r_in,  cy + s0*r_in,
                 cx + c1*r_out, cy + s1*r_out,
                 cx + c1*r_in,  cy + s1*r_in,  r, g, b, a, sw, sh);
    }
}

void push_diamond(float cx, float cy, float rad, float thick,
                  float r, float g, float b, float a, float sw, float sh) {
    push_line(cx, cy - rad, cx + rad, cy, thick, r, g, b, a, sw, sh);
    push_line(cx + rad, cy, cx, cy + rad, thick, r, g, b, a, sw, sh);
    push_line(cx, cy + rad, cx - rad, cy, thick, r, g, b, a, sw, sh);
    push_line(cx - rad, cy, cx, cy - rad, thick, r, g, b, a, sw, sh);
}

void push_corner_brackets(float cx, float cy, float hw, float hh, float arm, float thick,
                          float r, float g, float b, float a, float sw, float sh) {
    // Top-left
    push_rect(cx - hw, cy - hh, arm, thick, r, g, b, a, sw, sh);
    push_rect(cx - hw, cy - hh, thick, arm, r, g, b, a, sw, sh);
    // Top-right
    push_rect(cx + hw - arm, cy - hh, arm, thick, r, g, b, a, sw, sh);
    push_rect(cx + hw - thick, cy - hh, thick, arm, r, g, b, a, sw, sh);
    // Bottom-left
    push_rect(cx - hw, cy + hh - thick, arm, thick, r, g, b, a, sw, sh);
    push_rect(cx - hw, cy + hh - arm, thick, arm, r, g, b, a, sw, sh);
    // Bottom-right
    push_rect(cx + hw - arm, cy + hh - thick, arm, thick, r, g, b, a, sw, sh);
    push_rect(cx + hw - thick, cy + hh - arm, thick, arm, r, g, b, a, sw, sh);
}

void push_pill_tag(float cx, float y, float scale, const char* txt,
                   float ar, float ag, float ab, float alpha, float sw, float sh) {
    size_t len = strlen(txt);
    float tw = static_cast<float>(len) * 6.0f * scale;
    float th = 7.0f * scale;
    float pad_x = 5.0f;
    float pad_y = 3.0f;
    float bx = cx - (tw * 0.5f) - pad_x;
    float bw = tw + pad_x * 2.0f;
    float bh = th + pad_y * 2.0f;
    // Drop shadow + military dark slate pill + accent left bar + crisp border
    push_rect(bx + 1.5f, y + 1.5f, bw, bh, 0.0f, 0.0f, 0.0f, 0.45f * alpha, sw, sh);
    push_rect(bx, y, bw, bh, 0.06f, 0.08f, 0.07f, 0.84f * alpha, sw, sh);
    push_rect(bx, y, 2.5f, bh, ar, ag, ab, 0.98f * alpha, sw, sh);
    push_rect(bx, y, bw, 1.0f, ar, ag, ab, 0.55f * alpha, sw, sh);
    push_rect(bx, y + bh - 1.0f, bw, 1.0f, ar, ag, ab, 0.55f * alpha, sw, sh);
    push_rect(bx + bw - 1.0f, y, 1.0f, bh, ar, ag, ab, 0.55f * alpha, sw, sh);
    push_text(bx + pad_x + 1.0f, y + pad_y, scale, txt, 0.95f, 0.97f, 0.93f, alpha, sw, sh);
}

bool project_world_to_screen(const float vp[16], float wx, float wy, float wz,
                             float sw, float sh, float& out_sx, float& out_sy, bool& out_in_front) {
    float cx = wx*vp[0] + wy*vp[4] + wz*vp[8]  + vp[12];
    float cy = wx*vp[1] + wy*vp[5] + wz*vp[9]  + vp[13];
    float cw = wx*vp[3] + wy*vp[7] + wz*vp[11] + vp[15];
    if (fabsf(cw) < 1e-5f) return false;
    out_in_front = (cw > 0.0f);
    float inv_w = 1.0f / fabsf(cw);
    float ndc_x = cx * inv_w;
    float ndc_y = cy * inv_w;
    if (cw < 0.0f) {
        ndc_x = -ndc_x;
        ndc_y = -ndc_y;
    }
    out_sx = (ndc_x * 0.5f + 0.5f) * sw;
    out_sy = (0.5f - ndc_y * 0.5f) * sh;
    return std::isfinite(out_sx) && std::isfinite(out_sy);
}

struct EdgeSlot { float x, y; };

void push_edge_indicator(float sx, float sy, bool in_front, float sw, float sh,
                         const char* label, float r, float g, float b, float alpha,
                         std::vector<EdgeSlot>& placed) {
    float cx = sw * 0.5f, cy = sh * 0.5f;
    float dx = sx - cx, dy = sy - cy;
    float len = sqrtf(dx*dx + dy*dy);
    if (len < 1.0f) { dx = 0.0f; dy = -1.0f; len = 1.0f; }
    dx /= len; dy /= len;
    if (!in_front && dy < 0.25f) {
        dy = (dy < 0.0f) ? -dy : dy;
    }
    // Keep clear of top toolbar (62px) and bottom platoon/unit cards (126px)!
    float left_b = 46.0f, right_b = sw - 46.0f;
    float top_b  = 64.0f, bot_b   = sh - 126.0f;
    float t = 1e9f;
    if (dx >  1e-4f) { float c = (right_b - cx) / dx; if (c < t) t = c; }
    if (dx < -1e-4f) { float c = (left_b  - cx) / dx; if (c < t) t = c; }
    if (dy >  1e-4f) { float c = (bot_b   - cy) / dy; if (c < t) t = c; }
    if (dy < -1e-4f) { float c = (top_b   - cy) / dy; if (c < t) t = c; }
    float ex = cx + dx * t;
    float ey = cy + dy * t;

    // Directional pointing chevron triangle
    float tip_x = ex + dx * 10.0f, tip_y = ey + dy * 10.0f;
    float px = -dy, py = dx;
    float b1_x = ex - dx * 5.0f + px * 6.5f, b1_y = ey - dy * 5.0f + py * 6.5f;
    float b2_x = ex - dx * 5.0f - px * 6.5f, b2_y = ey - dy * 5.0f - py * 6.5f;
    push_tri(tip_x, tip_y, b1_x, b1_y, b2_x, b2_y, r, g, b, alpha, sw, sh);

    // Compact label nudged inward and decluttered against already-placed edge badges!
    float lx = ex - dx * 36.0f;
    float ly = ey - dy * 18.0f - 7.0f;
    if (lx < 58.0f) lx = 58.0f;
    if (lx > sw - 58.0f) lx = sw - 58.0f;
    if (ly < top_b + 4.0f) ly = top_b + 4.0f;
    if (ly > bot_b - 18.0f) ly = bot_b - 18.0f;
    for (int iter = 0; iter < 6; ++iter) {
        bool hit = false;
        for (const auto& p : placed) {
            if (fabsf(p.x - lx) < 84.0f && fabsf(p.y - ly) < 17.0f) {
                ly += (ly > sh * 0.5f) ? -18.0f : 18.0f;
                hit = true;
                break;
            }
        }
        if (!hit) break;
    }
    placed.push_back({lx, ly});
    push_pill_tag(lx, ly, 1.05f, label, r, g, b, alpha, sw, sh);
}

void role_color(uint8_t role, float& r, float& g, float& b) {
    if (role == 0) { r = 0.94f; g = 0.76f; b = 0.28f; } // Host: Warm Tactical Brass/Gold
    else           { r = 0.26f; g = 0.86f; b = 0.94f; } // Client: Crisp Tactical Cyan
}

void render_diegetic_markers(const coop::HudSnapshot& snap, float sw, float sh) {
    if (!snap.lockstep_active) return;
    engine::DiegeticScene sc;
    if (!engine::get_diegetic_scene(sc)) return;

    uint64_t now_ms = GetTickCount64();
    float time_sec = static_cast<float>(now_ms % 600000ULL) / 1000.0f;

    float pr, pg, pb;
    role_color(sc.peer_role, pr, pg, pb);
    const char* peer_short = snap.peer_name.empty() ? (sc.peer_role == 0 ? "HOST" : "CLIENT") : snap.peer_name.c_str();
    std::vector<EdgeSlot> placed_edges;

    // ------------------------------------------------------------------
    // 1. Partner Camera / View Reticle (3D world + 2D Tactical Map)
    // ------------------------------------------------------------------
    if (sc.has_peer_cam) {
        float sx = 0, sy = 0;
        bool in_front = false;
        if (project_world_to_screen(sc.view_proj, sc.peer_cam[0], sc.peer_cam[1] + 1.5f, sc.peer_cam[2],
                                    sw, sh, sx, sy, in_front)) {
            float dx_w = sc.peer_cam[0] - sc.local_look[0];
            float dz_w = sc.peer_cam[2] - sc.local_look[2];
            int dist_m = static_cast<int>(sqrtf(dx_w*dx_w + dz_w*dz_w));
            bool on_screen = in_front && sx >= 24.0f && sx <= sw - 24.0f && sy >= 56.0f && sy <= sh - 116.0f;
            if (on_screen) {
                // Fade down gently when partner is looking right at our screen center so it never distracts
                float d_center = sqrtf((sx - sw*0.5f)*(sx - sw*0.5f) + (sy - sh*0.5f)*(sy - sh*0.5f));
                float alpha = (d_center < 110.0f) ? (0.20f + 0.65f * (d_center / 110.0f)) : 0.85f;
                float hw = sc.local_map_open ? 28.0f : 18.0f;
                float hh = sc.local_map_open ? 18.0f : 12.0f;
                push_corner_brackets(sx, sy, hw, hh, 7.0f, 1.8f, pr, pg, pb, alpha, sw, sh);
                // Tiny center reticle dot
                push_rect(sx - 1.5f, sy - 1.5f, 3.0f, 3.0f, pr, pg, pb, alpha * 0.9f, sw, sh);
                char tag[48];
                snprintf(tag, sizeof(tag), "%s %s", peer_short, sc.peer_map_open ? "[MAP]" : "VIEW");
                push_pill_tag(sx, sy + hh + 4.0f, 1.0f, tag, pr, pg, pb, alpha * 0.92f, sw, sh);
            } else if (dist_m > 80) {
                char tag[48];
                snprintf(tag, sizeof(tag), "%s %dm", peer_short, dist_m);
                push_edge_indicator(sx, sy, in_front, sw, sh, tag, pr, pg, pb, 0.72f, placed_edges);
            }
        }
    }

    // ------------------------------------------------------------------
    // 2. Soft Platoon Claim Badges & Partner Selected / Ordered Units
    // ------------------------------------------------------------------
    struct Cluster {
        float sx, sy;
        int   peer_sel_count;
        bool  has_order;
        uint8_t order_role;
        float order_age;
        uint8_t claim_owner;
    };
    std::vector<Cluster> clusters;

    for (const auto& u : sc.unit_markers) {
        float sx = 0, sy = 0;
        bool in_front = false;
        if (!project_world_to_screen(sc.view_proj, u.x, u.y + 4.0f, u.z, sw, sh, sx, sy, in_front)) continue;
        if (!in_front || sx < 16.0f || sx > sw - 16.0f || sy < 54.0f || sy > sh - 112.0f) continue;

        // Per-unit crisp diegetic chevron when partner has this unit selected
        if (u.peer_selected) {
            float bob = sinf(time_sec * 4.5f) * 2.0f;
            float cy = sy - 10.0f + bob;
            // Subtle dark outline + crisp downward chevron
            push_tri(sx, cy + 7.0f, sx - 6.5f, cy - 1.0f, sx + 6.5f, cy - 1.0f, 0.04f, 0.05f, 0.05f, 0.78f, sw, sh);
            push_tri(sx, cy + 5.2f, sx - 4.8f, cy,        sx + 4.8f, cy,        pr, pg, pb, 0.95f, sw, sh);
        }

        // Per-unit expanding pulse ring when partner just issued an order!
        if (u.peer_ordered && u.order_age_sec < 4.0f) {
            float orr, org, orb;
            role_color(u.order_sender_role, orr, org, orb);
            float fade = 1.0f - (u.order_age_sec / 4.0f);
            float phase = fmodf(u.order_age_sec, 1.0f);
            push_ring(sx, sy, 8.0f + phase * 18.0f, 1.8f, 20, orr, org, orb, fade * (1.0f - phase) * 0.95f, sw, sh);
        }

        // Cluster nearby screen markers (within 42px) so platoon text badges never overlap!
        bool merged = false;
        for (auto& c : clusters) {
            float d2 = (c.sx - sx)*(c.sx - sx) + (c.sy - sy)*(c.sy - sy);
            if (d2 < 42.0f * 42.0f) {
                if (u.peer_selected) c.peer_sel_count++;
                if (u.peer_ordered && (!c.has_order || u.order_age_sec < c.order_age)) {
                    c.has_order = true;
                    c.order_role = u.order_sender_role;
                    c.order_age = u.order_age_sec;
                }
                if (u.claim_owner && !c.claim_owner) c.claim_owner = u.claim_owner;
                merged = true;
                break;
            }
        }
        if (!merged) {
            clusters.push_back({sx, sy, u.peer_selected ? 1 : 0, u.peer_ordered,
                                u.order_sender_role, u.order_age_sec, u.claim_owner});
        }
    }

    for (const auto& c : clusters) {
        float y_cursor = c.sy - 26.0f;
        if (c.has_order && c.order_age < 4.0f) {
            float orr, org, orb;
            role_color(c.order_role, orr, org, orb);
            float fade = (c.order_age > 2.8f) ? (1.0f - (c.order_age - 2.8f) / 1.2f) : 1.0f;
            char tag[48];
            snprintf(tag, sizeof(tag), "%s ORDER", c.order_role == 0 ? "HOST" : "CLIENT");
            push_pill_tag(c.sx, y_cursor, 1.05f, tag, orr, org, orb, fade * 0.95f, sw, sh);
            y_cursor -= 16.0f;
        } else if (c.peer_sel_count > 0) {
            char tag[48];
            if (c.peer_sel_count > 1) snprintf(tag, sizeof(tag), "%s (%d)", peer_short, c.peer_sel_count);
            else                      snprintf(tag, sizeof(tag), "%s", peer_short);
            push_pill_tag(c.sx, y_cursor, 1.0f, tag, pr, pg, pb, 0.88f, sw, sh);
            y_cursor -= 15.0f;
        }
        if (c.claim_owner == 1 || c.claim_owner == 2) {
            float cr, cg, cb;
            role_color(c.claim_owner == 1 ? 0 : 1, cr, cg, cb);
            const char* ctag = (c.claim_owner == 1) ? "[H] HOST" : "[C] CLIENT";
            push_pill_tag(c.sx, y_cursor, 1.0f, ctag, cr, cg, cb, 0.92f, sw, sh);
        }
    }

    // ------------------------------------------------------------------
    // 3. Tactical World/Map Pings (MOVE / ENEMY / DEFEND) + Off-Screen Arrows
    // ------------------------------------------------------------------
    std::vector<EdgeSlot> placed_ping_tags;
    for (const auto& pg_item : sc.pings) {
        float age = static_cast<float>(now_ms - pg_item.created_ms) / 1000.0f;
        if (age < 0.0f || age > 8.0f) continue;

        float fade = (age > 6.5f) ? (1.0f - (age - 6.5f) / 1.5f) : 1.0f;
        float pop  = (age < 0.22f) ? (0.4f + 0.6f * (age / 0.22f)) : 1.0f;

        float r = 0.28f, g = 0.88f, b = 0.96f;
        const char* kname = "MOVE";
        if (pg_item.kind == 1) { r = 0.96f; g = 0.30f; b = 0.22f; kname = "ENEMY"; }
        else if (pg_item.kind == 2) { r = 0.30f; g = 0.88f; b = 0.48f; kname = "DEFEND"; }

        float sx = 0, sy = 0;
        bool in_front = false;
        if (!project_world_to_screen(sc.view_proj, pg_item.x, pg_item.y + 1.5f, pg_item.z,
                                     sw, sh, sx, sy, in_front)) continue;

        float dx_w = pg_item.x - sc.local_look[0];
        float dz_w = pg_item.z - sc.local_look[2];
        int dist_m = static_cast<int>(sqrtf(dx_w*dx_w + dz_w*dz_w));

        bool on_screen = in_front && sx >= 24.0f && sx <= sw - 24.0f && sy >= 56.0f && sy <= sh - 116.0f;
        const char* who = (pg_item.sender_role == 0) ? "HOST" : "CLIENT";
        if (on_screen) {
            // Dual expanding radar ripple rings
            float r1 = fmodf(age, 1.4f) / 1.4f;
            float r2 = fmodf(age + 0.7f, 1.4f) / 1.4f;
            push_ring(sx, sy, (8.0f + r1 * 28.0f) * pop, 2.0f, 24, r, g, b, fade * (1.0f - r1) * 0.90f, sw, sh);
            push_ring(sx, sy, (8.0f + r2 * 28.0f) * pop, 1.4f, 24, r, g, b, fade * (1.0f - r2) * 0.65f, sw, sh);
            // Crisp military diamond + crosshair center
            push_diamond(sx, sy, 10.0f * pop, 2.2f, r, g, b, fade * 0.98f, sw, sh);
            push_line(sx - 15.0f*pop, sy, sx - 5.0f*pop, sy, 1.6f, r, g, b, fade * 0.9f, sw, sh);
            push_line(sx + 5.0f*pop,  sy, sx + 15.0f*pop, sy, 1.6f, r, g, b, fade * 0.9f, sw, sh);
            push_line(sx, sy - 15.0f*pop, sx, sy - 5.0f*pop, 1.6f, r, g, b, fade * 0.9f, sw, sh);
            push_line(sx, sy + 5.0f*pop,  sx, sy + 15.0f*pop, 1.6f, r, g, b, fade * 0.9f, sw, sh);
            push_rect(sx - 2.0f, sy - 2.0f, 4.0f, 4.0f, 1.0f, 0.98f, 0.94f, fade, sw, sh);

            char tag[48];
            snprintf(tag, sizeof(tag), "%s: %s", who, kname);
            float ty = sy - 30.0f;
            for (int iter = 0; iter < 5; ++iter) {
                bool hit = false;
                for (const auto& pt : placed_ping_tags) {
                    if (fabsf(pt.x - sx) < 88.0f && fabsf(pt.y - ty) < 17.0f) {
                        ty -= 18.0f;
                        hit = true;
                        break;
                    }
                }
                if (!hit) break;
            }
            if (ty < 56.0f) ty = 56.0f;
            placed_ping_tags.push_back({sx, ty});
            push_pill_tag(sx, ty, 1.15f, tag, r, g, b, fade * 0.98f, sw, sh);
        } else {
            char tag[48];
            snprintf(tag, sizeof(tag), "%s %dm", kname, dist_m);
            push_edge_indicator(sx, sy, in_front, sw, sh, tag, r, g, b, fade * 0.95f, placed_edges);
        }
    }
}

void poll_hotkeys(const coop::HudSnapshot& snap) {
    // Only process hotkeys for the currently focused window (critical for 1-PC 2-instance testing!)
    if (g_subclassed_hwnd && engine::get_real_foreground_window() != g_subclassed_hwnd) {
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
    // In 1-PC split-window mode, draw a crisp 3px focus border so it is unmistakable which side has input!
    if (engine::is_split_window_mode() && snap.bridge_connected) {
        bool focused = (engine::get_real_foreground_window() == desc.OutputWindow);
        float fr = 0.28f, fg = 0.30f, fb = 0.28f, fa = 0.45f;
        float bt = focused ? 3.0f : 1.5f;
        if (focused) {
            role_color(snap.is_host ? 0 : 1, fr, fg, fb);
            fa = 0.92f;
        }
        push_rect(0.0f, 0.0f, sw, bt, fr, fg, fb, fa, sw, sh);
        push_rect(0.0f, sh - bt, sw, bt, fr, fg, fb, fa, sw, sh);
        push_rect(0.0f, 0.0f, bt, sh, fr, fg, fb, fa, sw, sh);
        push_rect(sw - bt, 0.0f, bt, sh, fr, fg, fb, fa, sw, sh);
    }
    // Draw diegetic 3D / 2D tactical co-op markers underneath the top-left status card
    render_diegetic_markers(snap, sw, sh);

    // Position cleanly below the game's top tactical toolbar (never overlapping icons)
    float px = 12.0f;
    float py = (sh * 0.105f > 56.0f) ? (sh * 0.105f) : 56.0f;
    float pw = 548.0f;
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
    snprintf(line3, sizeof(line3), "SEED:%08X DT1:%08X ORD:%u/%u [F9 HUD F10 PAUSE ALT+CLK PING ALT+T]",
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

void on_main_hwnd_created(void* hwnd) {
    ensure_window_hooks(static_cast<HWND>(hwnd));
}

void shutdown() {
    {
        std::lock_guard<std::mutex> lk(g_hwnd_mtx);
        if (g_subclassed_hwnd && IsWindow(g_subclassed_hwnd) &&
            GetWindowThreadProcessId(g_subclassed_hwnd, nullptr) == GetCurrentThreadId()) {
            RemoveWindowSubclass(g_subclassed_hwnd, &Detour_GameSubclassProc, COOP_SUBCLASS_ID);
            g_subclassed_hwnd = nullptr;
        }
    }
    release_all_d3d();
}

} // namespace gtmf::overlay
