#include "overlay.h"
#include "lockstep.h"
#include "engine_hooks.h"
#include "plugin_host.h"
#include "diag_capture.h"
#include "../common/azcf_opts.h"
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
#include <cmath>
#include <atomic>
#include <mutex>
#include <algorithm>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "gdi32.lib")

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
    float u, v;
    float r, g, b, a;
};

constexpr size_t MAX_VERTS = 262144;

const char* g_hlsl = R"(
Texture2D fontTex : register(t0);
SamplerState fontSamp : register(s0);
struct VSIn {
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR;
};
struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR;
};
PSIn VSMain(VSIn v) {
    PSIn o;
    o.pos = float4(v.pos, 0.0, 1.0);
    o.uv  = v.uv;
    o.col = v.col;
    return o;
}
float4 PSMain(PSIn i) : SV_TARGET {
    return i.col * fontTex.Sample(fontSamp, i.uv);
}
)";

using RenderPrePresent_t = void(__fastcall*)(void* render_d3d11);
hook::InlineHook g_hk_pre_present;
constexpr uintptr_t BASIC_RENDER_PRE_PRESENT_RVA = 0x86680; // stolen = 18 bytes, called right before [rcx+0x50]->Present()

ID3D11Device*             g_dev       = nullptr;
ID3D11DeviceContext*      g_ctx       = nullptr;
ID3D11VertexShader*       g_vs        = nullptr;
ID3D11PixelShader*        g_ps        = nullptr;
ID3D11InputLayout*        g_il        = nullptr;
ID3D11Buffer*             g_vb        = nullptr;
ID3D11BlendState*         g_bs        = nullptr;
ID3D11RasterizerState*    g_rs        = nullptr;
ID3D11DepthStencilState*  g_ds        = nullptr;
ID3D11Texture2D*          g_font_tex  = nullptr;
ID3D11ShaderResourceView* g_font_srv  = nullptr;
ID3D11SamplerState*       g_font_samp = nullptr;

constexpr int   kAtlasW = 512;
constexpr int   kAtlasH = 256;
constexpr float kSolidU = 1.5f / static_cast<float>(kAtlasW);
constexpr float kSolidV = 1.5f / static_cast<float>(kAtlasH);

struct GlyphMetric {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
    float w_px = 0.0f, h_px = 0.0f, adv_px = 0.0f;
};
bool        g_atlas_ready = false;
GlyphMetric g_glyphs[95] = {};
float       g_atlas_cap_h = 18.0f;

std::vector<Vertex2D>   g_verts;
std::atomic<bool>       g_visible{true};
std::atomic<bool>       g_menu_open{false};
bool                    g_menu_key_prev = false;
bool                    g_user_toggled_hud = false;

// In-Game Co-op Menu state (main UI thread)
struct MenuConfig {
    bool        loaded = false;
    std::string player_name = "Player";
    std::string host_ip     = "127.0.0.1";
    std::string port_str    = "27055";
    int         input_delay = 4;
    bool        show_peer_view    = true;
    bool        show_pings        = true;
    bool        show_unit_markers = true;
    bool        show_claims       = true;
    bool        compact_hud       = false;
    bool        hud_min           = false;
    int         hud_x             = -1;   // 0..1000 = share of the free space left/above the panel, -1 = default corner
    int         hud_y             = -1;
};

struct UiRect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const {
        return w > 0 && h > 0 && px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

MenuConfig  g_cfg;
int         g_menu_tab = 0;          // 0=SESSION, 1=BATTLE, 2=MARKERS & HUD
int         g_active_field = -1;     // -1=none, 0=player_name, 1=host_ip, 2=port
float       g_mouse_x = 0.0f;
float       g_mouse_y = 0.0f;
bool        g_mouse_down = false;
bool        g_click_pending = false;
float       g_click_x = 0.0f;
float       g_click_y = 0.0f;
float       g_last_sw = 1280.0f;
float       g_last_sh = 720.0f;
UiRect      g_pill_rect{};           // Clickable CO-OP pill / button hit rect
UiRect      g_hud_rect{};            // whole co-op panel in battle: drag to move
UiRect      g_min_rect{};            // [-] button on it
bool        g_hud_press = false;     // left button went down on the panel
bool        g_hud_moved = false;
float       g_grab_x = 0.0f, g_grab_y = 0.0f, g_press_x = 0.0f, g_press_y = 0.0f;
float       g_menu_anim = 0.0f;      // 0..1 smooth fade/slide
uint64_t    g_last_frame_ms = 0;
std::string g_toast_msg;
uint64_t    g_toast_until_ms = 0;
DWORD       g_spawned_bridge_pid = 0;

void show_toast(const std::string& msg, uint64_t dur_ms = 3500) {
    g_toast_msg = msg;
    g_toast_until_ms = GetTickCount64() + dur_ms;
}

void load_menu_config() {
    if (g_cfg.loaded) return;
    g_cfg.loaded = true;
    char buf[128] = {};
    GetPrivateProfileStringA("coop", "player_name", "Player", buf, sizeof(buf), ".\\gtmf_coop.ini");
    g_cfg.player_name = buf;
    GetPrivateProfileStringA("coop", "host_ip", "127.0.0.1", buf, sizeof(buf), ".\\gtmf_coop.ini");
    g_cfg.host_ip = buf;
    GetPrivateProfileStringA("coop", "port", "27055", buf, sizeof(buf), ".\\gtmf_coop.ini");
    g_cfg.port_str = buf;
    g_cfg.input_delay       = GetPrivateProfileIntA("coop", "input_delay", 4, ".\\gtmf_coop.ini");
    if (g_cfg.input_delay < 1 || g_cfg.input_delay > 12) g_cfg.input_delay = 4;
    g_cfg.show_peer_view    = GetPrivateProfileIntA("ui", "show_peer_view", 1, ".\\gtmf_coop.ini") != 0;
    g_cfg.show_pings        = GetPrivateProfileIntA("ui", "show_pings", 1, ".\\gtmf_coop.ini") != 0;
    g_cfg.show_unit_markers = GetPrivateProfileIntA("ui", "show_unit_markers", 1, ".\\gtmf_coop.ini") != 0;
    g_cfg.show_claims       = GetPrivateProfileIntA("ui", "show_claims", 1, ".\\gtmf_coop.ini") != 0;
    g_cfg.compact_hud       = GetPrivateProfileIntA("ui", "compact_hud", 0, ".\\gtmf_coop.ini") != 0;
    g_cfg.hud_min           = GetPrivateProfileIntA("ui", "hud_min", 0, ".\\gtmf_coop.ini") != 0;
    auto pos = [](const char* key) {
        const int v = static_cast<int>(GetPrivateProfileIntA("ui", key, -1, ".\\gtmf_coop.ini"));
        return v >= 0 && v <= 1000 ? v : -1;
    };
    g_cfg.hud_x = pos("hud_x");
    g_cfg.hud_y = pos("hud_y");
}

void save_menu_config() {
    WritePrivateProfileStringA("coop", "player_name", g_cfg.player_name.c_str(), ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("coop", "host_ip", g_cfg.host_ip.c_str(), ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("coop", "port", g_cfg.port_str.c_str(), ".\\gtmf_coop.ini");
    char num[16];
    snprintf(num, sizeof(num), "%d", g_cfg.input_delay);
    WritePrivateProfileStringA("coop", "input_delay", num, ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "show_peer_view",    g_cfg.show_peer_view ? "1" : "0", ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "show_pings",        g_cfg.show_pings ? "1" : "0", ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "show_unit_markers", g_cfg.show_unit_markers ? "1" : "0", ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "show_claims",       g_cfg.show_claims ? "1" : "0", ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "compact_hud",       g_cfg.compact_hud ? "1" : "0", ".\\gtmf_coop.ini");
    WritePrivateProfileStringA("ui", "hud_min",           g_cfg.hud_min ? "1" : "0", ".\\gtmf_coop.ini");
    snprintf(num, sizeof(num), "%d", g_cfg.hud_x);
    WritePrivateProfileStringA("ui", "hud_x", num, ".\\gtmf_coop.ini");
    snprintf(num, sizeof(num), "%d", g_cfg.hud_y);
    WritePrivateProfileStringA("ui", "hud_y", num, ".\\gtmf_coop.ini");
}

void stop_coop_bridge_from_menu() {
    coop::LockstepManager::instance().request_bridge_shutdown();
    if (g_spawned_bridge_pid != 0) {
        HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, g_spawned_bridge_pid);
        if (hp) {
            if (WaitForSingleObject(hp, 500) == WAIT_TIMEOUT) {
                TerminateProcess(hp, 0);
            }
            CloseHandle(hp);
        }
        g_spawned_bridge_pid = 0;
    }
    show_toast("CO-OP DISCONNECTED -- RETURNED TO SINGLE-PLAYER");
}

void spawn_coop_bridge_from_menu(bool as_host) {
    save_menu_config();
    int port = atoi(g_cfg.port_str.c_str());
    if (port < 1024 || port > 65535) port = 27055;
    std::string ip = g_cfg.host_ip.empty() ? "127.0.0.1" : g_cfg.host_ip;
    std::string name = g_cfg.player_name.empty() ? (as_host ? "Host" : "Client") : g_cfg.player_name;
    // Strip quotes from player name for safe command line
    for (char& ch : name) { if (ch == '"') ch = ' '; }
    int slot = coop::LockstepManager::instance().slot();

    char winpos_env[64] = {};
    std::string wp_arg;
    if (GetEnvironmentVariableA("GTMF_COOP_WINPOS", winpos_env, sizeof(winpos_env)) > 0 && winpos_env[0]) {
        wp_arg = std::string(" --winpos ") + winpos_env;
    }

    char cmd[512];
    if (as_host) {
        snprintf(cmd, sizeof(cmd),
                 "\"gtmf_coop_bridge.exe\" --host --port %d --slot %d --name \"%s\" --delay %d --auto-exit%s",
                 port, slot, name.c_str(), g_cfg.input_delay, wp_arg.c_str());
    } else {
        snprintf(cmd, sizeof(cmd),
                 "\"gtmf_coop_bridge.exe\" --join %s --port %d --slot %d --name \"%s\" --delay %d --auto-exit%s",
                 ip.c_str(), port, slot, name.c_str(), g_cfg.input_delay, wp_arg.c_str());
    }

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessA(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        g_spawned_bridge_pid = pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        // Never log cmd itself: it holds the host's address, and players post these logs publicly.
        LOG_INFO("In-game menu spawned %s bridge (PID=%lu): port=%d slot=%d name='%s' delay=%d%s%s",
                 as_host ? "HOST" : "CLIENT", g_spawned_bridge_pid, port, slot, name.c_str(), g_cfg.input_delay,
                 wp_arg.c_str(), as_host ? "" : " (host address not logged)");
        char msg[128];
        if (as_host) snprintf(msg, sizeof(msg), "HOSTING CO-OP ON TCP %d (WAITING FOR PARTNER)", port);
        else         snprintf(msg, sizeof(msg), "CONNECTING TO %s:%d...", ip.c_str(), port);
        show_toast(msg, 4500);
    } else {
        LOG_ERROR("In-game menu failed to launch gtmf_coop_bridge.exe (err=%lu)", GetLastError());
        show_toast("ERROR: GTMF_COOP_BRIDGE.EXE NOT FOUND IN GAME ROOT!", 5000);
    }
}

void set_menu_open(bool open, const coop::HudSnapshot* snap_opt = nullptr) {
    bool prev = g_menu_open.exchange(open);
    if (open && !prev) {
        load_menu_config();
        g_active_field = -1;
        g_click_pending = false;
        // Release any OS cursor trap immediately so the player can reach every button
        ::ClipCursor(nullptr);
        if (snap_opt && snap_opt->lockstep_active) {
            g_menu_tab = 1; // Default to BATTLE tab when inside an active Co-op battle
        } else if (snap_opt && snap_opt->peer_connected && !coop::LockstepManager::instance().is_tacgame() &&
                   !coop::LockstepManager::instance().is_prebattle_cleared()) {
            g_menu_tab = 3; // Auto-focus PRE-BATTLE review tab when settings/mods differ in lobby!
        } else {
            g_menu_tab = 0; // Default to SESSION tab in Main Menu or when offline
        }
    } else if (!open && prev) {
        if (g_active_field != -1) {
            save_menu_config();
            g_active_field = -1;
        }
        g_click_pending = false;
    }
}

HWND                    g_tracked_hwnd = nullptr;

// NOTE: Never call SetWindowLongPtr or SetWindowSubclass on the game's HWND!
// Steam Overlay (gameoverlayrenderer64.dll) hooks SetWindowLongPtrW and enters a
// 51,000-frame recursive stack overflow (0xC00000FD) when any mod mutates GWLP_WNDPROC
// before or after Steam Overlay attaches. Instead, engine_hooks.cpp wraps wc.lpfnWndProc
// cleanly at RegisterClassExA time (100% invisible to Steam Overlay!).
void track_game_hwnd(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    g_tracked_hwnd = hwnd;
    engine::set_game_hwnd(hwnd);
}

void release_all_d3d() {
    g_atlas_ready = false;
    if (g_font_samp) { g_font_samp->Release(); g_font_samp = nullptr; }
    if (g_font_srv)  { g_font_srv->Release();  g_font_srv  = nullptr; }
    if (g_font_tex)  { g_font_tex->Release();  g_font_tex  = nullptr; }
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

void build_font_atlas() {
    g_atlas_ready = false;
    if (!g_dev) return;

    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = kAtlasW;
    bmi.bmiHeader.biHeight      = -kAtlasH;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint8_t* dib_bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&dib_bits), nullptr, 0);
    if (!hbm || !dib_bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(hdc);
        return;
    }
    memset(dib_bits, 0, static_cast<size_t>(kAtlasW) * kAtlasH * 4);
    HGDIOBJ old_bm = SelectObject(hdc, hbm);

    HFONT hfont = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Bahnschrift");
    if (!hfont) {
        hfont = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    if (!hfont) {
        SelectObject(hdc, old_bm);
        DeleteObject(hbm);
        DeleteDC(hdc);
        return;
    }

    HGDIOBJ old_font = SelectObject(hdc, hfont);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));

    TEXTMETRICA tm{};
    GetTextMetricsA(hdc, &tm);
    g_atlas_cap_h = static_cast<float>((std::max)(12L, tm.tmAscent));

    constexpr int kCellW = 32;
    constexpr int kCellH = 38;
    constexpr int kCols  = 16;
    constexpr int kStartY = 16;

    for (int i = 0; i < 95; ++i) {
        char ch = static_cast<char>(32 + i);
        SIZE sz{};
        GetTextExtentPoint32A(hdc, &ch, 1, &sz);
        int col = i % kCols;
        int row = i / kCols;
        int px  = col * kCellW + 2;
        int py  = kStartY + row * kCellH + 2;
        TextOutA(hdc, px, py, &ch, 1);

        float gw = static_cast<float>((std::min)(kCellW - 4, static_cast<int>(sz.cx) + 2));
        float gh = static_cast<float>((std::min)(kCellH - 4, static_cast<int>(sz.cy) + 2));
        g_glyphs[i].u0     = static_cast<float>(px) / static_cast<float>(kAtlasW);
        g_glyphs[i].v0     = static_cast<float>(py) / static_cast<float>(kAtlasH);
        g_glyphs[i].u1     = static_cast<float>(px + gw) / static_cast<float>(kAtlasW);
        g_glyphs[i].v1     = static_cast<float>(py + gh) / static_cast<float>(kAtlasH);
        g_glyphs[i].w_px   = gw;
        g_glyphs[i].h_px   = gh;
        g_glyphs[i].adv_px = static_cast<float>(sz.cx);
    }
    GdiFlush();

    std::vector<uint32_t> rgba(static_cast<size_t>(kAtlasW) * kAtlasH, 0);
    for (int y = 0; y < kAtlasH; ++y) {
        for (int x = 0; x < kAtlasW; ++x) {
            size_t idx = static_cast<size_t>(y) * kAtlasW + x;
            if (x < 4 && y < 4) {
                rgba[idx] = 0xFFFFFFFFu;
            } else {
                uint8_t r = dib_bits[idx * 4 + 2];
                float lum = powf(static_cast<float>(r) / 255.0f, 0.85f);
                uint8_t a = static_cast<uint8_t>((std::min)(255.0f, lum * 255.0f + 0.5f));
                rgba[idx] = (static_cast<uint32_t>(a) << 24) | 0x00FFFFFFu;
            }
        }
    }

    SelectObject(hdc, old_font);
    DeleteObject(hfont);
    SelectObject(hdc, old_bm);
    DeleteObject(hbm);
    DeleteDC(hdc);

    D3D11_TEXTURE2D_DESC td{};
    td.Width            = kAtlasW;
    td.Height           = kAtlasH;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_IMMUTABLE;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem     = rgba.data();
    init.SysMemPitch = kAtlasW * 4;

    if (SUCCEEDED(g_dev->CreateTexture2D(&td, &init, &g_font_tex)) && g_font_tex) {
        if (SUCCEEDED(g_dev->CreateShaderResourceView(g_font_tex, nullptr, &g_font_srv)) && g_font_srv) {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD         = D3D11_FLOAT32_MAX;
            if (SUCCEEDED(g_dev->CreateSamplerState(&sd, &g_font_samp)) && g_font_samp) {
                g_atlas_ready = true;
            }
        }
    }
}

bool ensure_d3d_resources(IDXGISwapChain* sc) {
    if (g_dev) {
        ID3D11Device* cur_dev = nullptr;
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&cur_dev))) && cur_dev) {
            if (cur_dev != g_dev) release_all_d3d();
            cur_dev->Release();
        }
    }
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

        D3D11_INPUT_ELEMENT_DESC ied[3] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        g_dev->CreateInputLayout(ied, 3, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &g_il);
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

        build_font_atlas();
    }
    return g_dev && g_ctx && g_vs && g_ps && g_il && g_vb && g_bs;
}

void push_rect(float x, float y, float w, float h, float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 6 > MAX_VERTS) return;
    float x0 = (x / sw) * 2.0f - 1.0f;
    float y0 = 1.0f - (y / sh) * 2.0f;
    float x1 = ((x + w) / sw) * 2.0f - 1.0f;
    float y1 = 1.0f - ((y + h) / sh) * 2.0f;
    g_verts.push_back({x0, y0, kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({x1, y0, kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({x1, y1, kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({x0, y0, kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({x1, y1, kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({x0, y1, kSolidU, kSolidV, r, g, b, a});
}

void push_tex_quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                   float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 6 > MAX_VERTS) return;
    float x0 = (x / sw) * 2.0f - 1.0f;
    float y0 = 1.0f - (y / sh) * 2.0f;
    float x1 = ((x + w) / sw) * 2.0f - 1.0f;
    float y1 = 1.0f - ((y + h) / sh) * 2.0f;
    g_verts.push_back({x0, y0, u0, v0, r, g, b, a});
    g_verts.push_back({x1, y0, u1, v0, r, g, b, a});
    g_verts.push_back({x1, y1, u1, v1, r, g, b, a});
    g_verts.push_back({x0, y0, u0, v0, r, g, b, a});
    g_verts.push_back({x1, y1, u1, v1, r, g, b, a});
    g_verts.push_back({x0, y1, u0, v1, r, g, b, a});
}

float measure_text_width(const char* txt, float scale) {
    if (!txt) return 0.0f;
    if (!g_atlas_ready) return static_cast<float>(strlen(txt)) * 6.0f * scale;
    float s = (11.5f * scale) / g_atlas_cap_h;
    float w = 0.0f;
    for (const char* p = txt; *p; ++p) {
        int idx = static_cast<unsigned char>(*p) - 32;
        if (idx >= 0 && idx < 95) w += g_glyphs[idx].adv_px * s;
        else                      w += 6.0f * scale;
    }
    return w;
}

void push_text(float x, float y, float scale, const char* txt, float r, float g, float b, float a, float sw, float sh) {
    if (!txt) return;
    if (!g_atlas_ready) {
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
        return;
    }

    float s = (11.5f * scale) / g_atlas_cap_h;
    float cx = x;
    float cy = y - 2.0f * scale;
    for (const char* p = txt; *p; ++p) {
        int idx = static_cast<unsigned char>(*p) - 32;
        if (idx >= 0 && idx < 95) {
            const GlyphMetric& gm = g_glyphs[idx];
            if (idx > 0 && gm.w_px > 0.0f && gm.h_px > 0.0f) {
                float gw = gm.w_px * s;
                float gh = gm.h_px * s;
                push_tex_quad(cx + 1.0f, cy + 1.0f, gw, gh, gm.u0, gm.v0, gm.u1, gm.v1,
                              0.0f, 0.0f, 0.0f, 0.70f * a, sw, sh);
                push_tex_quad(cx, cy, gw, gh, gm.u0, gm.v0, gm.u1, gm.v1,
                              r, g, b, a, sw, sh);
            }
            cx += gm.adv_px * s;
        } else {
            cx += 6.0f * scale;
        }
    }
}

void push_tri(float x0, float y0, float x1, float y1, float x2, float y2,
              float r, float g, float b, float a, float sw, float sh) {
    if (g_verts.size() + 3 > MAX_VERTS) return;
    auto nx = [&](float x) { return (x / sw) * 2.0f - 1.0f; };
    auto ny = [&](float y) { return 1.0f - (y / sh) * 2.0f; };
    g_verts.push_back({nx(x0), ny(y0), kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({nx(x1), ny(y1), kSolidU, kSolidV, r, g, b, a});
    g_verts.push_back({nx(x2), ny(y2), kSolidU, kSolidV, r, g, b, a});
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
    float tw = measure_text_width(txt, scale);
    float th = g_atlas_ready ? (10.5f * scale) : (7.0f * scale);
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
    if (g_cfg.show_peer_view && sc.has_peer_cam) {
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
        if (g_cfg.show_unit_markers && u.peer_selected) {
            float bob = sinf(time_sec * 4.5f) * 2.0f;
            float cy = sy - 10.0f + bob;
            // Subtle dark outline + crisp downward chevron
            push_tri(sx, cy + 7.0f, sx - 6.5f, cy - 1.0f, sx + 6.5f, cy - 1.0f, 0.04f, 0.05f, 0.05f, 0.78f, sw, sh);
            push_tri(sx, cy + 5.2f, sx - 4.8f, cy,        sx + 4.8f, cy,        pr, pg, pb, 0.95f, sw, sh);
        }

        // Per-unit expanding pulse ring when partner just issued an order!
        if (g_cfg.show_unit_markers && u.peer_ordered && u.order_age_sec < 4.0f) {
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
        if (g_cfg.show_unit_markers && c.has_order && c.order_age < 4.0f) {
            float orr, org, orb;
            role_color(c.order_role, orr, org, orb);
            float fade = (c.order_age > 2.8f) ? (1.0f - (c.order_age - 2.8f) / 1.2f) : 1.0f;
            char tag[48];
            snprintf(tag, sizeof(tag), "%s ORDER", c.order_role == 0 ? "HOST" : "CLIENT");
            push_pill_tag(c.sx, y_cursor, 1.05f, tag, orr, org, orb, fade * 0.95f, sw, sh);
            y_cursor -= 16.0f;
        } else if (g_cfg.show_unit_markers && c.peer_sel_count > 0) {
            char tag[48];
            if (c.peer_sel_count > 1) snprintf(tag, sizeof(tag), "%s (%d)", peer_short, c.peer_sel_count);
            else                      snprintf(tag, sizeof(tag), "%s", peer_short);
            push_pill_tag(c.sx, y_cursor, 1.0f, tag, pr, pg, pb, 0.88f, sw, sh);
            y_cursor -= 15.0f;
        }
        if (g_cfg.show_claims && (c.claim_owner == 1 || c.claim_owner == 2)) {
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
    if (g_cfg.show_pings) for (const auto& pg_item : sc.pings) {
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

// Plugin overlay draw bridge (bound per frame to current swapchain dims & camera)
static float                 g_plg_sw = 1280.0f;
static float                 g_plg_sh = 720.0f;
static bool                  g_plg_has_cam = false;
static engine::DiegeticScene g_plg_cam{};
static bool                  g_plg_close_req = false;

static void plg_push_rect(float x, float y, float w, float h, float r, float g, float b, float a) {
    push_rect(x, y, w, h, r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_border(float x, float y, float w, float h, float t, float r, float g, float b, float a) {
    push_rect(x, y, w, t, r, g, b, a, g_plg_sw, g_plg_sh);
    push_rect(x, y + h - t, w, t, r, g, b, a, g_plg_sw, g_plg_sh);
    push_rect(x, y, t, h, r, g, b, a, g_plg_sw, g_plg_sh);
    push_rect(x + w - t, y, t, h, r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_line(float x0, float y0, float x1, float y1, float t, float r, float g, float b, float a) {
    push_line(x0, y0, x1, y1, t, r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_tri(float x0, float y0, float x1, float y1, float x2, float y2, float r, float g, float b, float a) {
    push_tri(x0, y0, x1, y1, x2, y2, r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_ring(float cx, float cy, float rad, float t, int segs, float r, float g, float b, float a) {
    push_ring(cx, cy, rad, t, segs, r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_text(float x, float y, float sc, const char* txt, float r, float g, float b, float a) {
    push_text(x, y, sc, txt ? txt : "", r, g, b, a, g_plg_sw, g_plg_sh);
}
void push_text_centered(float x, float y, float w, float h, float scale, const char* txt,
                        float r, float g, float b, float a, float sw, float sh);
static void plg_push_text_centered(float x, float y, float w, float h, float sc, const char* txt, float r, float g, float b, float a) {
    push_text_centered(x, y, w, h, sc, txt ? txt : "", r, g, b, a, g_plg_sw, g_plg_sh);
}
static void plg_push_pill_tag(float cx, float cy, float sc, const char* txt, float ar, float ag, float ab, float a) {
    push_pill_tag(cx, cy, sc, txt ? txt : "", ar, ag, ab, a, g_plg_sw, g_plg_sh);
}
static bool plg_project_world(float wx, float wy, float wz, float* out_sx, float* out_sy) {
    if (!g_plg_has_cam || !out_sx || !out_sy) return false;
    bool in_front = false;
    return project_world_to_screen(g_plg_cam.view_proj, wx, wy, wz, g_plg_sw, g_plg_sh, *out_sx, *out_sy, in_front) && in_front;
}
bool ui_button(float x, float y, float w, float h, const char* label, float scale,
               float ar, float ag, float ab, bool active, bool disabled, float alpha, float sw, float sh);
static bool plg_ui_button(float x, float y, float w, float h, const char* label, float sc,
                          float ar, float ag, float ab, bool active, bool disabled, float alpha) {
    return ui_button(x, y, w, h, label ? label : "", sc, ar, ag, ab, active, disabled, alpha, g_plg_sw, g_plg_sh);
}
static void plg_show_toast(const char* msg) {
    if (msg) show_toast(msg);
}
static void plg_close_menu() {
    g_plg_close_req = true;
}

static GtmfOverlayDrawV1 make_plugin_draw(float sw, float sh) {
    g_plg_sw = sw;
    g_plg_sh = sh;
    g_plg_has_cam = engine::get_diegetic_scene(g_plg_cam);
    g_plg_close_req = false;
    return GtmfOverlayDrawV1{
        &plg_push_rect, &plg_push_border, &plg_push_line, &plg_push_tri, &plg_push_ring,
        &plg_push_text, &plg_push_text_centered, &plg_push_pill_tag, &plg_project_world,
        &plg_ui_button, &plg_show_toast, &plg_close_menu, sw, sh
    };
}

void push_border(float x, float y, float w, float h, float thick,
                 float r, float g, float b, float a, float sw, float sh) {
    push_rect(x, y, w, thick, r, g, b, a, sw, sh);
    push_rect(x, y + h - thick, w, thick, r, g, b, a, sw, sh);
    push_rect(x, y, thick, h, r, g, b, a, sw, sh);
    push_rect(x + w - thick, y, thick, h, r, g, b, a, sw, sh);
}

void push_text_centered(float x, float y, float w, float h, float scale, const char* txt,
                        float r, float g, float b, float a, float sw, float sh) {
    float tw = measure_text_width(txt, scale);
    float th = g_atlas_ready ? (10.5f * scale) : (7.0f * scale);
    float tx = x + (w - tw) * 0.5f;
    float ty = y + (h - th) * 0.5f;
    push_text(tx, ty, scale, txt, r, g, b, a, sw, sh);
}

bool ui_button(float x, float y, float w, float h, const char* label, float text_scale,
               float ar, float ag, float ab, bool active, bool disabled, float alpha, float sw, float sh) {
    UiRect rc{x, y, w, h};
    bool hover = !disabled && rc.contains(g_mouse_x, g_mouse_y);
    bool clicked = !disabled && g_click_pending && rc.contains(g_click_x, g_click_y);
    bool pressed = hover && g_mouse_down;

    float bg_r = active ? ar * 0.32f : (hover ? 0.16f : 0.11f);
    float bg_g = active ? ag * 0.32f : (hover ? 0.19f : 0.13f);
    float bg_b = active ? ab * 0.32f : (hover ? 0.17f : 0.12f);
    if (pressed) { bg_r *= 1.25f; bg_g *= 1.25f; bg_b *= 1.25f; }
    if (disabled) { bg_r = 0.08f; bg_g = 0.09f; bg_b = 0.09f; }

    float ba = disabled ? 0.25f : (active ? 0.95f : (hover ? 0.85f : 0.45f));
    float br = active || hover ? ar : 0.38f;
    float bg = active || hover ? ag : 0.44f;
    float bb = active || hover ? ab : 0.36f;

    push_rect(x, y, w, h, bg_r, bg_g, bg_b, 0.94f * alpha, sw, sh);
    if (active) {
        push_rect(x, y, 3.0f, h, ar, ag, ab, 0.98f * alpha, sw, sh);
    }
    push_border(x, y, w, h, active || hover ? 1.5f : 1.0f, br, bg, bb, ba * alpha, sw, sh);

    float tr = disabled ? 0.45f : (active || hover ? 0.98f : 0.86f);
    float tg = disabled ? 0.48f : (active || hover ? 0.98f : 0.89f);
    float tb = disabled ? 0.45f : (active || hover ? 0.92f : 0.82f);
    push_text_centered(x, y + (pressed ? 1.0f : 0.0f), w, h, text_scale, label, tr, tg, tb, alpha, sw, sh);
    return clicked;
}

void ui_textbox(int field_id, float x, float y, float w, float h, const char* label,
                const std::string& val, float alpha, float sw, float sh) {
    push_text(x, y - 15.0f, 1.15f, label, 0.72f, 0.78f, 0.66f, alpha, sw, sh);
    UiRect rc{x, y, w, h};
    bool hover = rc.contains(g_mouse_x, g_mouse_y);
    bool focused = (g_active_field == field_id);
    if (g_click_pending && rc.contains(g_click_x, g_click_y)) {
        g_active_field = field_id;
        focused = true;
    }

    push_rect(x, y, w, h, focused ? 0.05f : 0.04f, focused ? 0.07f : 0.05f, focused ? 0.06f : 0.05f, 0.96f * alpha, sw, sh);
    float br = focused ? 0.94f : (hover ? 0.62f : 0.34f);
    float bg = focused ? 0.76f : (hover ? 0.68f : 0.40f);
    float bb = focused ? 0.28f : (hover ? 0.50f : 0.32f);
    push_border(x, y, w, h, focused ? 1.8f : 1.0f, br, bg, bb, 0.92f * alpha, sw, sh);

    float scale = 1.40f;
    float th = g_atlas_ready ? (10.5f * scale) : (7.0f * scale);
    float ty = y + (h - th) * 0.5f;
    push_text(x + 10.0f, ty, scale, val.c_str(), 0.96f, 0.97f, 0.92f, alpha, sw, sh);
    if (focused && ((GetTickCount64() / 480ULL) % 2ULL == 0)) {
        float cx = x + 10.0f + measure_text_width(val.c_str(), scale) + 1.0f;
        if (cx < x + w - 6.0f) {
            push_rect(cx, ty - 1.0f, 2.0f, th + 2.0f, 0.94f, 0.76f, 0.28f, alpha, sw, sh);
        }
    }
}

bool ui_checkbox(float x, float y, float w, float h, const char* label, bool& val, float alpha, float sw, float sh) {
    UiRect rc{x, y, w, h};
    bool hover = rc.contains(g_mouse_x, g_mouse_y);
    bool clicked = g_click_pending && rc.contains(g_click_x, g_click_y);
    if (clicked) {
        val = !val;
        save_menu_config();
    }
    if (hover) {
        push_rect(x, y, w, h, 0.13f, 0.16f, 0.14f, 0.65f * alpha, sw, sh);
    }
    float bx = x + 6.0f;
    float by = y + (h - 18.0f) * 0.5f;
    push_rect(bx, by, 18.0f, 18.0f, 0.04f, 0.06f, 0.05f, 0.95f * alpha, sw, sh);
    push_border(bx, by, 18.0f, 18.0f, 1.5f,
                val ? 0.58f : (hover ? 0.60f : 0.36f),
                val ? 0.82f : (hover ? 0.66f : 0.42f),
                val ? 0.42f : (hover ? 0.52f : 0.34f),
                0.95f * alpha, sw, sh);
    if (val) {
        push_rect(bx + 4.0f, by + 4.0f, 10.0f, 10.0f, 0.42f, 0.86f, 0.44f, 0.98f * alpha, sw, sh);
    }
    float cb_th = g_atlas_ready ? (10.5f * 1.3f) : (7.0f * 1.3f);
    push_text(bx + 28.0f, y + (h - cb_th) * 0.5f, 1.3f, label,
              hover ? 0.98f : 0.88f, hover ? 0.99f : 0.91f, hover ? 0.94f : 0.85f, alpha, sw, sh);
    return clicked;
}

void paste_clipboard_into_active_field() {
    if (g_active_field < 0 || g_active_field > 2) return;
    if (!OpenClipboard(g_tracked_hwnd)) return;
    HANDLE h = GetClipboardData(CF_TEXT);
    if (h) {
        const char* p = static_cast<const char*>(GlobalLock(h));
        if (p) {
            std::string& dst = (g_active_field == 0) ? g_cfg.player_name
                             : (g_active_field == 1) ? g_cfg.host_ip
                             : g_cfg.port_str;
            size_t max_len = (g_active_field == 0) ? 24 : (g_active_field == 1 ? 45 : 5);
            dst.clear();
            for (; *p && dst.size() < max_len; ++p) {
                char c = *p;
                if (c == '\r' || c == '\n') break;
                if (g_active_field == 2) {
                    if (c >= '0' && c <= '9') dst.push_back(c);
                } else if (g_active_field == 1) {
                    if ((c >= '0' && c <= '9') || c == '.' || c == ':' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-') dst.push_back(c);
                } else {
                    if (c >= 32 && c <= 126 && c != '"') dst.push_back(c);
                }
            }
            GlobalUnlock(h);
            save_menu_config();
        }
    }
    CloseClipboard();
}

void render_ingame_menu(const coop::HudSnapshot& snap, float sw, float sh) {
    uint64_t now = GetTickCount64();
    float dt = (g_last_frame_ms == 0) ? 0.016f : static_cast<float>(now - g_last_frame_ms) / 1000.0f;
    if (dt < 0.0f || dt > 0.1f) dt = 0.016f;
    g_last_frame_ms = now;

    bool open = g_menu_open.load();
    float target = open ? 1.0f : 0.0f;
    g_menu_anim += (target - g_menu_anim) * (dt * 14.0f > 1.0f ? 1.0f : dt * 14.0f);
    if (fabsf(g_menu_anim - target) < 0.01f) g_menu_anim = target;
    if (g_menu_anim <= 0.01f) {
        g_click_pending = false;
        return;
    }

    // Keep mouse coords fresh even if WM_MOUSEMOVE was quiet
    if (g_tracked_hwnd) {
        POINT pt{};
        RECT crc{};
        if (GetCursorPos(&pt) && ScreenToClient(g_tracked_hwnd, &pt) && GetClientRect(g_tracked_hwnd, &crc)) {
            int cw = crc.right - crc.left;
            int ch = crc.bottom - crc.top;
            if (cw > 0 && ch > 0) {
                g_mouse_x = static_cast<float>(pt.x) * (sw / static_cast<float>(cw));
                g_mouse_y = static_cast<float>(pt.y) * (sh / static_cast<float>(ch));
            }
        }
    }

    float a = g_menu_anim;
    // Soft translucent vignette behind modal
    push_rect(0.0f, 0.0f, sw, sh, 0.02f, 0.03f, 0.025f, 0.52f * a, sw, sh);

    static bool g_pb_diffs_only = false;
    static int  g_pb_page = 0;

    float mw = (g_menu_tab == 3) ? 684.0f : 640.0f;
    float mh = (g_menu_tab == 3) ? (engine::has_pending_host_battle_launch() ? 586.0f : 542.0f)
                                 : (plugin_host::has_battle_tab_plugins() ? 566.0f : 492.0f);
    if (mw > sw - 28.0f) mw = sw - 28.0f;
    if (mh > sh - 28.0f) mh = sh - 28.0f;
    float mx = (sw - mw) * 0.5f;
    float my = (sh - mh) * 0.5f + (1.0f - a) * 14.0f;

    // Click outside modal closes it cleanly
    UiRect modal_rc{mx, my, mw, mh};
    if (open && g_click_pending && !modal_rc.contains(g_click_x, g_click_y)) {
        set_menu_open(false);
        g_click_pending = false;
        return;
    }

    // Drop shadow + dark Eastern-Front slate body + brass top bar & crisp outline
    push_rect(mx + 6.0f, my + 6.0f, mw, mh, 0.0f, 0.0f, 0.0f, 0.58f * a, sw, sh);
    push_rect(mx, my, mw, mh, 0.06f, 0.08f, 0.07f, 0.96f * a, sw, sh);
    push_rect(mx, my, mw, 44.0f, 0.09f, 0.12f, 0.10f, 0.98f * a, sw, sh);
    push_rect(mx, my, mw, 3.0f, 0.78f, 0.66f, 0.30f, 0.98f * a, sw, sh);
    push_border(mx, my, mw, mh, 1.5f, 0.42f, 0.48f, 0.36f, 0.90f * a, sw, sh);

    // Header status LED + Title + Close [X]
    float lr = 0.55f, lg = 0.58f, lb = 0.55f;
    if (snap.desync_detected)       { lr = 0.96f; lg = 0.22f; lb = 0.22f; }
    else if (snap.lockstep_active)  { lr = 0.28f; lg = 0.92f; lb = 0.42f; }
    else if (snap.peer_connected)   { lr = 0.28f; lg = 0.86f; lb = 0.94f; }
    else if (snap.bridge_connected) { lr = 0.94f; lg = 0.72f; lb = 0.24f; }
    push_rect(mx + 16.0f, my + 16.0f, 12.0f, 12.0f, lr, lg, lb, a, sw, sh);
    push_text(mx + 36.0f, my + 15.0f, 1.65f, "GTMF CO-OP CONTROL", 0.96f, 0.96f, 0.90f, a, sw, sh);

    const char* role_badge = !snap.bridge_connected ? "OFFLINE" : (snap.is_host ? "HOST" : "CLIENT");
    float rbr = 0.55f, rbg = 0.60f, rbb = 0.55f;
    if (snap.bridge_connected) role_color(snap.is_host ? 0 : 1, rbr, rbg, rbb);
    push_pill_tag(mx + mw - 102.0f, my + 12.0f, 1.25f, role_badge, rbr, rbg, rbb, a, sw, sh);

    if (ui_button(mx + mw - 44.0f, my + 9.0f, 32.0f, 26.0f, "X", 1.45f,
                  0.92f, 0.34f, 0.28f, false, false, a, sw, sh)) {
        set_menu_open(false);
        g_click_pending = false;
        return;
    }

    // 4 Navigation Tabs (SESSION | PRE-BATTLE | BATTLE | MARKERS & HUD)
    proto::PreBattleStatePayload pb_nav{};
    bool has_pb_nav = coop::LockstepManager::instance().get_prebattle_state(pb_nav) && pb_nav.peer_received != 0;
    bool pb_needs_review = has_pb_nav && !pb_nav.all_green && !(pb_nav.host_agreed && pb_nav.client_agreed);

    float tx = mx + 16.0f;
    float ty = my + 52.0f;
    float tw = (mw - 32.0f - 24.0f) / 4.0f;
    if (ui_button(tx, ty, tw, 30.0f, "SESSION", 1.28f, 0.94f, 0.76f, 0.28f, g_menu_tab == 0, false, a, sw, sh)) {
        g_menu_tab = 0; g_active_field = -1;
    }
    const char* pb_lbl = pb_needs_review ? "PRE-BATTLE (!)" : (has_pb_nav && pb_nav.all_green ? "PRE-BATTLE [OK]" : "PRE-BATTLE");
    float pbr = pb_needs_review ? 0.96f : (has_pb_nav && pb_nav.all_green ? 0.30f : 0.94f);
    float pbg = pb_needs_review ? 0.44f : (has_pb_nav && pb_nav.all_green ? 0.88f : 0.76f);
    float pbb = pb_needs_review ? 0.20f : (has_pb_nav && pb_nav.all_green ? 0.44f : 0.28f);
    if (ui_button(tx + (tw + 8.0f), ty, tw, 30.0f, pb_lbl, 1.18f, pbr, pbg, pbb, g_menu_tab == 3, false, a, sw, sh)) {
        g_menu_tab = 3; g_active_field = -1;
    }
    if (ui_button(tx + (tw + 8.0f) * 2.0f, ty, tw, 30.0f, "BATTLE", 1.28f, 0.94f, 0.76f, 0.28f, g_menu_tab == 1, false, a, sw, sh)) {
        g_menu_tab = 1; g_active_field = -1;
    }
    if (ui_button(tx + (tw + 8.0f) * 3.0f, ty, tw, 30.0f, "MARKERS & HUD", 1.15f, 0.94f, 0.76f, 0.28f, g_menu_tab == 2, false, a, sw, sh)) {
        g_menu_tab = 2; g_active_field = -1;
    }

    // Content container
    float cx = mx + 16.0f;
    float cy = my + 92.0f;
    float cw = mw - 32.0f;

    if (g_menu_tab == 0) {
        // --- TAB 0: SESSION (Host / Join / Disconnect) ---
        push_rect(cx, cy, cw, 50.0f, 0.09f, 0.11f, 0.10f, 0.92f * a, sw, sh);
        push_border(cx, cy, cw, 50.0f, 1.0f, 0.30f, 0.36f, 0.28f, 0.85f * a, sw, sh);
        push_rect(cx, cy, 4.0f, 50.0f, lr, lg, lb, 0.95f * a, sw, sh);

        char st1[128], st2[128];
        if (!snap.bridge_connected) {
            snprintf(st1, sizeof(st1), "STATUS: OFFLINE (SINGLE-PLAYER)");
            snprintf(st2, sizeof(st2), "CLICK HOST CO-OP OR ENTER HOST IP AND CLICK JOIN CO-OP");
        } else if (!snap.peer_connected) {
            snprintf(st1, sizeof(st1), "STATUS: %s -- WAITING FOR PARTNER",
                     snap.is_host ? "HOSTING SESSION" : "CONNECTING TO HOST");
            snprintf(st2, sizeof(st2), "TCP PORT %s  |  DELAY %d TURNS  |  SLOT %d",
                     g_cfg.port_str.c_str(), g_cfg.input_delay, coop::LockstepManager::instance().slot());
        } else {
            snprintf(st1, sizeof(st1), "STATUS: LINKED WITH %s  (RTT %ums)",
                     snap.peer_name.empty() ? "PARTNER" : snap.peer_name.c_str(), snap.rtt_ms);
            snprintf(st2, sizeof(st2), "%s  |  %s",
                     snap.is_host ? "YOU ARE HOST (PICK ANY SKIRMISH OR CAMPAIGN)" : "YOU ARE CLIENT (AUTO-JOINS HOST BATTLE)",
                     snap.lockstep_active ? "LOCKSTEP ACTIVE" : "IN LOBBY");
        }
        push_text(cx + 14.0f, cy + 10.0f, 1.35f, st1, 0.96f, 0.97f, 0.91f, a, sw, sh);
        push_text(cx + 14.0f, cy + 31.0f, 1.10f, st2, 0.72f, 0.80f, 0.68f, a, sw, sh);

        // Editable inputs: Player Name, Port, Slot info
        float r1y = cy + 74.0f;
        ui_textbox(0, cx, r1y, 286.0f, 34.0f, "PLAYER NAME", g_cfg.player_name, a, sw, sh);
        ui_textbox(2, cx + 300.0f, r1y, 134.0f, 34.0f, "TCP PORT", g_cfg.port_str, a, sw, sh);

        push_text(cx + 448.0f, r1y - 15.0f, 1.15f, "INSTANCE SLOT", 0.72f, 0.78f, 0.66f, a, sw, sh);
        push_rect(cx + 448.0f, r1y, cw - 448.0f, 34.0f, 0.08f, 0.10f, 0.09f, 0.88f * a, sw, sh);
        push_border(cx + 448.0f, r1y, cw - 448.0f, 34.0f, 1.0f, 0.28f, 0.34f, 0.28f, 0.80f * a, sw, sh);
        char slb[32];
        snprintf(slb, sizeof(slb), "SLOT %d", coop::LockstepManager::instance().slot());
        push_text_centered(cx + 448.0f, r1y, cw - 448.0f, 34.0f, 1.35f, slb, 0.80f, 0.86f, 0.76f, a, sw, sh);

        // Host IP + [PASTE IP] button
        float r2y = cy + 136.0f;
        ui_textbox(1, cx, r2y, cw - 156.0f, 34.0f, "HOST IP ADDRESS (FOR JOINING LAN / WAN)", g_cfg.host_ip, a, sw, sh);
        if (ui_button(cx + cw - 144.0f, r2y, 144.0f, 34.0f, "PASTE IP", 1.30f,
                      0.56f, 0.72f, 0.50f, false, false, a, sw, sh)) {
            g_active_field = 1;
            paste_clipboard_into_active_field();
            show_toast("PASTED HOST IP FROM CLIPBOARD");
        }

        // Delay Presets
        float r3y = cy + 196.0f;
        push_text(cx, r3y - 15.0f, 1.15f, "LOCKSTEP INPUT DELAY (HOST SETTING AUTO-SYNCS TO CLIENT)", 0.72f, 0.78f, 0.66f, a, sw, sh);
        float dw = (cw - 16.0f) / 3.0f;
        if (ui_button(cx, r3y, dw, 32.0f, "2: LAN / 1-PC (100ms)", 1.18f,
                      0.94f, 0.76f, 0.28f, g_cfg.input_delay == 2, false, a, sw, sh)) {
            g_cfg.input_delay = 2; save_menu_config();
        }
        if (ui_button(cx + dw + 8.0f, r3y, dw, 32.0f, "4: WAN (200ms)", 1.18f,
                      0.94f, 0.76f, 0.28f, g_cfg.input_delay == 4, false, a, sw, sh)) {
            g_cfg.input_delay = 4; save_menu_config();
        }
        if (ui_button(cx + (dw + 8.0f) * 2.0f, r3y, dw, 32.0f, "6: HIGH RTT (300ms)", 1.18f,
                      0.94f, 0.76f, 0.28f, g_cfg.input_delay == 6, false, a, sw, sh)) {
            g_cfg.input_delay = 6; save_menu_config();
        }

        // Primary Action Buttons
        float r4y = cy + 248.0f;
        if (!snap.bridge_connected) {
            float bw = (cw - 14.0f) * 0.5f;
            if (ui_button(cx, r4y, bw, 46.0f, "HOST CO-OP", 1.65f,
                          0.94f, 0.76f, 0.28f, true, false, a, sw, sh)) {
                g_active_field = -1;
                spawn_coop_bridge_from_menu(true);
            }
            if (ui_button(cx + bw + 14.0f, r4y, bw, 46.0f, "JOIN CO-OP", 1.65f,
                          0.26f, 0.86f, 0.94f, true, false, a, sw, sh)) {
                g_active_field = -1;
                spawn_coop_bridge_from_menu(false);
            }
        } else {
            if (ui_button(cx, r4y, cw, 46.0f, "DISCONNECT / STOP CO-OP", 1.55f,
                          0.92f, 0.28f, 0.24f, true, false, a, sw, sh)) {
                g_active_field = -1;
                stop_coop_bridge_from_menu();
            }
        }

        // Bottom info tip box
        float r5y = cy + 308.0f;
        push_rect(cx, r5y, cw, 44.0f, 0.05f, 0.07f, 0.06f, 0.86f * a, sw, sh);
        push_border(cx, r5y, cw, 44.0f, 1.0f, 0.24f, 0.30f, 0.24f, 0.75f * a, sw, sh);
        push_text(cx + 10.0f, r5y + 8.0f, 1.08f, "HOST PICKS ANY WW2 OR DLC SKIRMISH / CAMPAIGN -- CLIENT AUTO-JOINS!", 0.78f, 0.85f, 0.74f, a, sw, sh);
        char wan_tip[128];
        snprintf(wan_tip, sizeof(wan_tip), "WAN TIP: FORWARD TCP %s ON HOST ROUTER OR USE TAILSCALE / ZEROTIER", g_cfg.port_str.c_str());
        push_text(cx + 10.0f, r5y + 25.0f, 1.05f, wan_tip, 0.60f, 0.68f, 0.58f, a, sw, sh);
    } else if (g_menu_tab == 1) {
        // --- TAB 1: BATTLE CONTROLS & TELEMETRY ---
        float bw2 = (cw - 12.0f) * 0.5f;
        auto draw_card = [&](float x, float y, float w, float h, const char* title, const char* v1, const char* v2) {
            push_rect(x, y, w, h, 0.09f, 0.11f, 0.10f, 0.92f * a, sw, sh);
            push_border(x, y, w, h, 1.0f, 0.30f, 0.36f, 0.28f, 0.80f * a, sw, sh);
            push_text(x + 10.0f, y + 8.0f, 1.08f, title, 0.62f, 0.72f, 0.58f, a, sw, sh);
            push_text(x + 10.0f, y + 24.0f, 1.38f, v1, 0.95f, 0.97f, 0.91f, a, sw, sh);
            push_text(x + 10.0f, y + 42.0f, 1.08f, v2, 0.74f, 0.80f, 0.70f, a, sw, sh);
        };

        char v1[64], v2[64];
        snprintf(v1, sizeof(v1), "%s", snap.lockstep_active ? "LOCKSTEP ACTIVE" : (snap.bridge_connected ? "IN LOBBY" : "OFFLINE"));
        snprintf(v2, sizeof(v2), "ROLE: %s", snap.bridge_connected ? (snap.is_host ? "HOST" : "CLIENT") : "SINGLE-PLAYER");
        draw_card(cx, cy, bw2, 60.0f, "SESSION STATE", v1, v2);

        snprintf(v1, sizeof(v1), "%s", snap.peer_connected ? (snap.peer_name.empty() ? "CONNECTED" : snap.peer_name.c_str()) : "NO PARTNER");
        snprintf(v2, sizeof(v2), "PING RTT: %u ms", snap.rtt_ms);
        draw_card(cx + bw2 + 12.0f, cy, bw2, 60.0f, "CO-OP PARTNER", v1, v2);

        snprintf(v1, sizeof(v1), "TURN %u   (%.1fx)", snap.current_turn, snap.speed_x100 / 100.0f);
        snprintf(v2, sizeof(v2), "STATE: %s", snap.paused ? "PAUSED" : (snap.stalled ? "SYNCING..." : "RUNNING"));
        draw_card(cx, cy + 70.0f, bw2, 60.0f, "SIMULATION CLOCK", v1, v2);

        snprintf(v1, sizeof(v1), "DT1: %08X", snap.last_dt1_hash);
        snprintf(v2, sizeof(v2), "SEED: %08X  ORD: %u/%u", snap.battle_seed, snap.orders_sent, snap.orders_executed);
        draw_card(cx + bw2 + 12.0f, cy + 70.0f, bw2, 60.0f, "DETERMINISM SYNC", v1, v2);

        // Deployment Ready Box
        float dy = cy + 144.0f;
        push_rect(cx, dy, cw, 68.0f, 0.08f, 0.10f, 0.09f, 0.92f * a, sw, sh);
        push_border(cx, dy, cw, 68.0f, 1.0f, 0.34f, 0.40f, 0.30f, 0.85f * a, sw, sh);
        bool host_rdy   = snap.is_host ? snap.local_deploy_ready : snap.peer_deploy_ready;
        bool client_rdy = snap.is_host ? snap.peer_deploy_ready  : snap.local_deploy_ready;
        push_text(cx + 12.0f, dy + 10.0f, 1.15f, "DEPLOYMENT PHASE SYNC", 0.72f, 0.78f, 0.66f, a, sw, sh);
        char dep_txt[96];
        if (snap.battle_started) {
            snprintf(dep_txt, sizeof(dep_txt), "BATTLE IN PROGRESS -- BOTH PLAYERS DEPLOYED");
        } else {
            snprintf(dep_txt, sizeof(dep_txt), "HOST: [%s]    CLIENT: [%s]",
                     host_rdy ? "READY" : "WAITING", client_rdy ? "READY" : "WAITING");
        }
        push_text(cx + 12.0f, dy + 34.0f, 1.35f, dep_txt, 0.95f, 0.96f, 0.89f, a, sw, sh);
        bool can_rdy = snap.lockstep_active && !snap.battle_started;
        if (ui_button(cx + cw - 196.0f, dy + 14.0f, 184.0f, 40.0f,
                      snap.local_deploy_ready ? "UNREADY" : "READY UP", 1.35f,
                      0.32f, 0.88f, 0.44f, snap.local_deploy_ready, !can_rdy, a, sw, sh)) {
            coop::LockstepManager::instance().request_deploy_ready();
        }

        // Pause & Speed Controls
        float sy2 = cy + 226.0f;
        push_text(cx, sy2 - 2.0f, 1.15f, "SYNCHRONIZED BATTLE CONTROLS", 0.72f, 0.78f, 0.66f, a, sw, sh);
        bool in_tac = snap.lockstep_active;
        if (ui_button(cx, sy2 + 16.0f, 240.0f, 42.0f,
                      snap.paused ? "RESUME BATTLE" : "PAUSE BATTLE", 1.30f,
                      0.94f, 0.76f, 0.28f, snap.paused, !in_tac, a, sw, sh)) {
            coop::LockstepManager::instance().request_pause_toggle();
        }
        float spx = cx + 254.0f;
        float spw = (cw - 254.0f - 16.0f) / 3.0f;
        if (ui_button(spx, sy2 + 16.0f, spw, 42.0f, "0.5x", 1.45f,
                      0.94f, 0.76f, 0.28f, in_tac && snap.speed_x100 <= 60, !in_tac, a, sw, sh)) {
            coop::LockstepManager::instance().request_speed_set(50);
        }
        if (ui_button(spx + spw + 8.0f, sy2 + 16.0f, spw, 42.0f, "1.0x", 1.45f,
                      0.94f, 0.76f, 0.28f, in_tac && snap.speed_x100 > 60 && snap.speed_x100 <= 140, !in_tac, a, sw, sh)) {
            coop::LockstepManager::instance().request_speed_set(100);
        }
        if (ui_button(spx + (spw + 8.0f) * 2.0f, sy2 + 16.0f, spw, 42.0f, "2.0x", 1.45f,
                      0.94f, 0.76f, 0.28f, in_tac && snap.speed_x100 > 140, !in_tac, a, sw, sh)) {
            coop::LockstepManager::instance().request_speed_set(200);
        }

        // Optional attached gameplay plugin slots
        float bny = cy + 294.0f;
        if (plugin_host::has_battle_tab_plugins()) {
            GtmfOverlayDrawV1 pdraw = make_plugin_draw(sw, sh);
            float ph_used = plugin_host::render_battle_tab_slots(
                &pdraw, cx, bny, cw, a,
                coop::LockstepManager::instance().is_tacgame(),
                engine::is_battle_phase_started());
            if (g_plg_close_req) {
                set_menu_open(false);
                g_click_pending = false;
                return;
            }
            if (ph_used > 0.0f) bny += ph_used + 10.0f;
        }

        // Sync Banner
        if (snap.version_mismatch) {
            push_rect(cx, bny, cw, 44.0f, 0.50f, 0.08f, 0.08f, 0.96f * a, sw, sh);
            push_text_centered(cx, bny, cw, 44.0f, 1.25f,
                               "CO-OP VERSION MISMATCH -- UPDATE BOTH PCS!",
                               1.0f, 0.92f, 0.92f, a, sw, sh);
        } else if (snap.desync_detected) {
            push_rect(cx, bny, cw, 44.0f, 0.46f, 0.08f, 0.08f, 0.94f * a, sw, sh);
            char ds[128];
            snprintf(ds, sizeof(ds), "DESYNC AT TURN %u  |  HOST:%08X  CLIENT:%08X",
                     snap.desync_turn, snap.desync_host_hash, snap.desync_client_hash);
            const std::string why = diag_capture::hud_text();
            if (!why.empty()) snprintf(ds, sizeof(ds), "DESYNC -- %s", why.c_str());
            push_text_centered(cx, bny, cw, 44.0f, 1.30f, ds, 1.0f, 0.92f, 0.92f, a, sw, sh);
        } else if (snap.mods_mismatch) {
            push_rect(cx, bny, cw, 44.0f, 0.42f, 0.24f, 0.05f, 0.94f * a, sw, sh);
            push_border(cx, bny, cw, 44.0f, 1.0f, 0.92f, 0.66f, 0.20f, 0.90f * a, sw, sh);
            push_text_centered(cx, bny, cw, 44.0f, 1.20f,
                               "MOD/DLC MISMATCH -- MATCH INSTALLED MODS ON BOTH PCS!",
                               1.0f, 0.95f, 0.80f, a, sw, sh);
        } else {
            push_rect(cx, bny, cw, 44.0f, 0.07f, 0.14f, 0.09f, 0.88f * a, sw, sh);
            push_border(cx, bny, cw, 44.0f, 1.0f, 0.24f, 0.56f, 0.30f, 0.80f * a, sw, sh);
            push_text_centered(cx, bny, cw, 44.0f, 1.25f,
                               snap.lockstep_active ? "DETERMINISTIC LOCKSTEP IN SYNC -- 0 DESYNCS"
                                                    : "START A BATTLE TO ACTIVATE LOCKSTEP CONTROLS",
                               0.72f, 0.92f, 0.74f, a, sw, sh);
        }
    } else if (g_menu_tab == 3) {
        // --- TAB 3: PRE-BATTLE VISUAL COMPARISON, BIDIRECTIONAL SYNC & AGREEMENT ---
        auto& ls = coop::LockstepManager::instance();
        proto::PreBattleStatePayload pb{};
        bool has_pb = ls.get_prebattle_state(pb);
        bool linked = snap.bridge_connected && snap.peer_connected && has_pb && pb.peer_received != 0;
        bool ver_ok  = linked && (pb.host_version == pb.client_version);
        bool mods_ok = linked && (pb.mods_state == proto::MODS_MATCH);
        bool mods_checking = linked && (pb.mods_state == proto::MODS_CHECKING);
        bool all_green = linked && (pb.all_green != 0);
        bool both_agreed = linked && (pb.host_agreed != 0) && (pb.client_agreed != 0);
        bool cleared = all_green || both_agreed;

        // 1. Top status banner (42px)
        float bnr_r = 0.09f, bnr_g = 0.11f, bnr_b = 0.10f;
        float bar_r = 0.55f, bar_g = 0.62f, bar_b = 0.54f;
        char b_line1[128], b_line2[128];
        if (!linked) {
            snprintf(b_line1, sizeof(b_line1), "PRE-BATTLE CHECK: WAITING FOR PARTNER CONNECTION");
            snprintf(b_line2, sizeof(b_line2), "CONNECT IN SESSION TAB TO COMPARE MODS & SIMULATION SETTINGS");
        } else if (all_green) {
            bnr_r = 0.06f; bnr_g = 0.18f; bnr_b = 0.10f;
            bar_r = 0.28f; bar_g = 0.90f; bar_b = 0.42f;
            snprintf(b_line1, sizeof(b_line1), "ALL GREEN -- VERSION, MODS & %zu SIM SETTINGS MATCH! (AUTO-PASS)", proto::SIM_OPT_COUNT);
            snprintf(b_line2, sizeof(b_line2), "%s",
                     pb.local_backup_active
                         ? "YOUR ORIGINAL USER_OPTS IS BACKED UP AND WILL AUTO-RESTORE AFTER BATTLE"
                         : "HOST CAN START ANY BATTLE IMMEDIATELY WITH ZERO MISMATCHES");
        } else if (both_agreed) {
            bnr_r = 0.16f; bnr_g = 0.14f; bnr_b = 0.06f;
            bar_r = 0.94f; bar_g = 0.78f; bar_b = 0.28f;
            snprintf(b_line1, sizeof(b_line1), "MUTUAL AGREEMENT REACHED -- READY TO LAUNCH");
            snprintf(b_line2, sizeof(b_line2), "BOTH PLAYERS REVIEWED DIFFERENCES AND AGREED TO PROCEED");
        } else if (mods_checking && ver_ok && pb.sim_diff_count == 0) {
            snprintf(b_line1, sizeof(b_line1), "COMPARING MOD FILES ON BOTH PCS...");
            snprintf(b_line2, sizeof(b_line2), "LARGE MODS CAN TAKE A FEW SECONDS THE FIRST TIME");
        } else {
            bnr_r = 0.28f; bnr_g = 0.12f; bnr_b = 0.06f;
            bar_r = 0.96f; bar_g = 0.42f; bar_b = 0.20f;
            snprintf(b_line1, sizeof(b_line1), "REVIEW REQUIRED: %s%s%u SIM SETTING(S) DIFFER",
                     ver_ok ? "" : "VERSION DIFF | ",
                     mods_ok || mods_checking ? "" : "MODS DIFF | ",
                     static_cast<unsigned>(pb.sim_diff_count));
            if (pb.mods_diff[0]) {
                pb.mods_diff[sizeof(pb.mods_diff) - 1] = '\0';
                snprintf(b_line2, sizeof(b_line2), strlen(pb.mods_diff) > 82 ? "%.80s.." : "%s", pb.mods_diff);
            } else {
                snprintf(b_line2, sizeof(b_line2), "SYNC IN EITHER DIRECTION BELOW OR BOTH CLICK AGREE BEFORE LAUNCH");
            }
        }
        push_rect(cx, cy, cw, 42.0f, bnr_r, bnr_g, bnr_b, 0.94f * a, sw, sh);
        push_border(cx, cy, cw, 42.0f, 1.0f, bar_r, bar_g, bar_b, 0.85f * a, sw, sh);
        push_rect(cx, cy, 4.0f, 42.0f, bar_r, bar_g, bar_b, 0.98f * a, sw, sh);
        push_text(cx + 12.0f, cy + 7.0f, 1.22f, b_line1, 0.97f, 0.97f, 0.92f, a, sw, sh);
        push_text(cx + 12.0f, cy + 25.0f, 1.02f, b_line2, 0.80f, 0.86f, 0.76f, a, sw, sh);

        // Column X positions across cw (~652px)
        float col_name = cx + 10.0f;
        float col_host = cx + 228.0f;
        float col_cli  = cx + 408.0f;
        float col_stat = cx + cw - 74.0f;

        // 2. Core Compatibility Box: Co-op Version + Active User Mods (52px)
        float core_y = cy + 48.0f;
        push_rect(cx, core_y, cw, 50.0f, 0.08f, 0.10f, 0.09f, 0.92f * a, sw, sh);
        push_border(cx, core_y, cw, 50.0f, 1.0f, 0.28f, 0.34f, 0.26f, 0.80f * a, sw, sh);
        // Row A: Protocol Version
        char hv_s[32], cv_s[32];
        snprintf(hv_s, sizeof(hv_s), linked || snap.is_host ? "PROTO v%u" : "--",
                 linked ? pb.host_version : static_cast<unsigned>(proto::PROTOCOL_VERSION));
        snprintf(cv_s, sizeof(cv_s), linked || !snap.is_host ? "PROTO v%u" : "--",
                 linked ? pb.client_version : static_cast<unsigned>(proto::PROTOCOL_VERSION));
        push_text(col_name, core_y + 7.0f, 1.08f, "CO-OP PROTOCOL", 0.76f, 0.82f, 0.72f, a, sw, sh);
        push_text(col_host, core_y + 7.0f, 1.08f, hv_s, 0.94f, 0.95f, 0.88f, a, sw, sh);
        push_text(col_cli,  core_y + 7.0f, 1.08f, cv_s, 0.94f, 0.95f, 0.88f, a, sw, sh);
        if (linked) {
            push_text(col_stat, core_y + 7.0f, 1.08f, ver_ok ? "MATCH" : "DIFF!",
                      ver_ok ? 0.32f : 0.98f, ver_ok ? 0.92f : 0.30f, ver_ok ? 0.44f : 0.24f, a, sw, sh);
        }
        // Row B: Active User Mods (priority >= 5, DLCs excluded)
        auto trunc_str = [](const char* src, char* dst, size_t max_chars) {
            if (!src || !src[0]) { snprintf(dst, max_chars + 1, "--"); return; }
            size_t n = strlen(src);
            if (n <= max_chars) { memcpy(dst, src, n + 1); return; }
            memcpy(dst, src, max_chars - 2);
            dst[max_chars - 2] = '.'; dst[max_chars - 1] = '.'; dst[max_chars] = '\0';
        };
        char hm_s[32], cm_s[32];
        trunc_str(has_pb ? pb.host_mods_summary : "--", hm_s, 24);
        trunc_str(has_pb ? pb.client_mods_summary : "--", cm_s, 24);
        if (linked && !mods_ok && !mods_checking) {
            push_rect(cx + 1.0f, core_y + 24.0f, cw - 2.0f, 24.0f, 0.34f, 0.14f, 0.06f, 0.72f * a, sw, sh);
        }
        push_text(col_name, core_y + 29.0f, 1.08f, "MODS (ORDER + FILES)", 0.76f, 0.82f, 0.72f, a, sw, sh);
        push_text(col_host, core_y + 29.0f, 1.05f, hm_s, 0.94f, 0.95f, 0.88f, a, sw, sh);
        push_text(col_cli,  core_y + 29.0f, 1.05f, cm_s, 0.94f, 0.95f, 0.88f, a, sw, sh);
        if (linked) {
            push_text(col_stat, core_y + 29.0f, 1.08f, mods_ok ? "MATCH" : mods_checking ? "CHECKING" : "DIFF!",
                      mods_ok ? 0.32f : 0.98f, mods_ok ? 0.92f : 0.30f, mods_ok ? 0.44f : 0.24f, a, sw, sh);
        }

        // 3. Gameplay / Simulation Options Comparison Table (diffs sorted first!)
        float tbl_y = core_y + 56.0f;
        float tbl_h = 216.0f;
        push_rect(cx, tbl_y, cw, tbl_h, 0.05f, 0.07f, 0.06f, 0.92f * a, sw, sh);
        push_border(cx, tbl_y, cw, tbl_h, 1.0f, 0.28f, 0.34f, 0.26f, 0.80f * a, sw, sh);
        // Header strip (26px)
        push_rect(cx + 1.0f, tbl_y + 1.0f, cw - 2.0f, 25.0f, 0.10f, 0.13f, 0.11f, 0.95f * a, sw, sh);
        push_text(col_name, tbl_y + 8.0f, 1.05f, "GAMEPLAY / SIM OPTION", 0.94f, 0.78f, 0.32f, a, sw, sh);
        push_text(col_host, tbl_y + 8.0f, 1.05f, "HOST", 0.94f, 0.78f, 0.32f, a, sw, sh);
        push_text(col_cli,  tbl_y + 8.0f, 1.05f, "CLIENT", 0.30f, 0.86f, 0.96f, a, sw, sh);
        // Filter & page controls right in the table header
        char all_lbl[16];
        snprintf(all_lbl, sizeof(all_lbl), "ALL (%zu)", proto::SIM_OPT_COUNT);
        if (ui_button(cx + cw - 178.0f, tbl_y + 3.0f, 92.0f, 20.0f,
                      g_pb_diffs_only ? "DIFFS ONLY" : all_lbl, 0.98f,
                      0.94f, 0.76f, 0.28f, g_pb_diffs_only, false, a, sw, sh)) {
            g_pb_diffs_only = !g_pb_diffs_only;
            g_pb_page = 0;
        }

        // Build ordered row list: diffs ALWAYS first, then matches
        std::vector<size_t> rows;
        rows.reserve(proto::SIM_OPT_COUNT);
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t k = 0; k < proto::SIM_OPT_COUNT; ++k) {
                bool hv = has_pb && ((pb.host_opts.valid_mask & (1u << k)) != 0);
                bool cv = has_pb && ((pb.client_opts.valid_mask & (1u << k)) != 0);
                bool is_diff = linked && hv && cv && (pb.host_opts.values[k] != pb.client_opts.values[k]);
                if (pass == 0 && is_diff) rows.push_back(k);
                if (pass == 1 && !is_diff && !g_pb_diffs_only) rows.push_back(k);
            }
        }
        constexpr int ROWS_PER_PAGE = 9;
        int total_pages = rows.empty() ? 1 : static_cast<int>((rows.size() + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE);
        if (g_pb_page >= total_pages) g_pb_page = total_pages - 1;
        if (g_pb_page < 0) g_pb_page = 0;

        char pg_s[16];
        snprintf(pg_s, sizeof(pg_s), "%d/%d", g_pb_page + 1, total_pages);
        if (ui_button(cx + cw - 82.0f, tbl_y + 3.0f, 22.0f, 20.0f, "<", 1.05f, 0.76f, 0.82f, 0.70f, false, g_pb_page == 0, a, sw, sh)) {
            g_pb_page--;
        }
        push_text_centered(cx + cw - 58.0f, tbl_y + 3.0f, 32.0f, 20.0f, 0.98f, pg_s, 0.84f, 0.88f, 0.80f, a, sw, sh);
        if (ui_button(cx + cw - 24.0f, tbl_y + 3.0f, 22.0f, 20.0f, ">", 1.05f, 0.76f, 0.82f, 0.70f, false, g_pb_page + 1 >= total_pages, a, sw, sh)) {
            g_pb_page++;
        }

        if (rows.empty()) {
            char ok_txt[64];
            snprintf(ok_txt, sizeof(ok_txt), "0 DIFFERENCES -- ALL %zu SIMULATION SETTINGS MATCH!", proto::SIM_OPT_COUNT);
            push_text_centered(cx, tbl_y + 32.0f, cw, tbl_h - 36.0f, 1.20f,
                               ok_txt,
                               0.34f, 0.90f, 0.46f, a, sw, sh);
        } else {
            int start_i = g_pb_page * ROWS_PER_PAGE;
            for (int r = 0; r < ROWS_PER_PAGE && (start_i + r) < static_cast<int>(rows.size()); ++r) {
                size_t k = rows[start_i + r];
                float ry = tbl_y + 28.0f + r * 20.5f;
                bool hv = has_pb && ((pb.host_opts.valid_mask & (1u << k)) != 0);
                bool cv = has_pb && ((pb.client_opts.valid_mask & (1u << k)) != 0);
                bool is_diff = linked && hv && cv && (pb.host_opts.values[k] != pb.client_opts.values[k]);
                if (is_diff) {
                    push_rect(cx + 2.0f, ry, cw - 4.0f, 19.5f, 0.34f, 0.14f, 0.06f, 0.78f * a, sw, sh);
                } else if (r & 1) {
                    push_rect(cx + 2.0f, ry, cw - 4.0f, 19.5f, 0.08f, 0.10f, 0.09f, 0.55f * a, sw, sh);
                }
                char hval[24] = "--", cval[24] = "--";
                if (hv) gtmf::azcf::format_sim_opt_value(k, pb.host_opts.values[k], hval, sizeof(hval));
                if (cv) gtmf::azcf::format_sim_opt_value(k, pb.client_opts.values[k], cval, sizeof(cval));

                push_text(col_name, ry + 5.0f, 1.05f, proto::kSimOptLabels[k],
                          is_diff ? 1.0f : 0.84f, is_diff ? 0.92f : 0.88f, is_diff ? 0.74f : 0.80f, a, sw, sh);
                push_text(col_host, ry + 5.0f, 1.05f, hval, 0.95f, 0.96f, 0.90f, a, sw, sh);
                push_text(col_cli,  ry + 5.0f, 1.05f, cval, 0.95f, 0.96f, 0.90f, a, sw, sh);
                if (linked && hv && cv) {
                    push_text(col_stat, ry + 5.0f, 1.02f, is_diff ? "DIFF" : "MATCH",
                              is_diff ? 0.98f : 0.32f, is_diff ? 0.38f : 0.88f, is_diff ? 0.22f : 0.44f, a, sw, sh);
                }
            }
        }

        // 4. Bidirectional Sync & Rescan Row (36px)
        float act_y = tbl_y + tbl_h + 8.0f;
        bool can_adopt = linked && pb.sim_diff_count > 0 && !ls.is_tacgame();
        const char* adopt_lbl = snap.is_host ? "ADOPT CLIENT'S SETTINGS" : "ADOPT HOST'S SETTINGS";
        if (ui_button(cx, act_y, 260.0f, 34.0f, adopt_lbl, 1.15f,
                      0.28f, 0.88f, 0.44f, can_adopt, !can_adopt, a, sw, sh)) {
            ls.send_prebattle_action(proto::PB_ACT_ADOPT_PEER);
            show_toast(snap.is_host
                ? "ADOPTED CLIENT'S SIM SETTINGS (ORIGINAL BACKED UP)"
                : "ADOPTED HOST'S SIM SETTINGS (ORIGINAL BACKED UP)");
        }
        bool can_restore = has_pb && pb.local_backup_active != 0 && !ls.is_tacgame();
        if (ui_button(cx + 270.0f, act_y, 198.0f, 34.0f, "RESTORE MY ORIGINAL", 1.12f,
                      0.94f, 0.76f, 0.28f, false, !can_restore, a, sw, sh)) {
            ls.send_prebattle_action(proto::PB_ACT_RESTORE_BACKUP);
            show_toast("RESTORED YOUR ORIGINAL USER_OPTS.CFGPACK");
        }
        if (ui_button(cx + 478.0f, act_y, cw - 478.0f, 34.0f, "RE-SCAN", 1.15f,
                      0.28f, 0.84f, 0.94f, false, !snap.bridge_connected, a, sw, sh)) {
            ls.send_prebattle_action(proto::PB_ACT_RESCAN);
            show_toast("RE-SCANNED LOCAL MODS & GAMEPLAY OPTIONS");
        }

        // 5. Mutual Visual Agreement Row (40px)
        float agr_y = act_y + 42.0f;
        push_rect(cx, agr_y, cw, 40.0f, 0.08f, 0.10f, 0.09f, 0.92f * a, sw, sh);
        push_border(cx, agr_y, cw, 40.0f, 1.0f, 0.30f, 0.36f, 0.28f, 0.80f * a, sw, sh);
        bool local_ag = snap.is_host ? (pb.host_agreed != 0) : (pb.client_agreed != 0);
        char ag_txt[128];
        if (!linked) {
            snprintf(ag_txt, sizeof(ag_txt), "WAITING FOR PARTNER TO CONNECT...");
        } else if (all_green) {
            snprintf(ag_txt, sizeof(ag_txt), "AUTO-PASS ACTIVE: ALL SETTINGS MATCH (NO MANUAL AGREE NEEDED)");
        } else {
            snprintf(ag_txt, sizeof(ag_txt), "MUTUAL AGREEMENT:  HOST [%s]   CLIENT [%s]",
                     pb.host_agreed ? "AGREED" : "REVIEW", pb.client_agreed ? "AGREED" : "REVIEW");
        }
        push_text(cx + 12.0f, agr_y + 14.0f, 1.12f, ag_txt, 0.94f, 0.95f, 0.88f, a, sw, sh);
        bool can_agree = linked && !all_green && !ls.is_tacgame();
        if (ui_button(cx + cw - 172.0f, agr_y + 5.0f, 162.0f, 30.0f,
                      local_ag ? "UNAGREE" : "AGREE TO DIFFS", 1.12f,
                      0.94f, 0.76f, 0.28f, local_ag, !can_agree, a, sw, sh)) {
            ls.send_prebattle_action(proto::PB_ACT_TOGGLE_AGREE);
        }

        // 6. Pending Host Battle Launch Bar (shown ONLY when Host clicked Start Battle while diffs existed!)
        if (snap.is_host && engine::has_pending_host_battle_launch()) {
            float ly = agr_y + 48.0f;
            float lw = (cw - 12.0f) * 0.62f;
            if (ui_button(cx, ly, lw, 38.0f, "START SYNCED BATTLE", 1.35f,
                          0.28f, 0.90f, 0.42f, cleared, !cleared, a, sw, sh)) {
                engine::launch_pending_host_battle(false);
            }
            if (ui_button(cx + lw + 12.0f, ly, cw - lw - 12.0f, 38.0f, "FORCE LAUNCH ANYWAY", 1.15f,
                          0.92f, 0.32f, 0.24f, false, false, a, sw, sh)) {
                engine::launch_pending_host_battle(true);
            }
        }
    } else {
        // --- TAB 2: MARKERS & HUD + HOTKEY GUIDE ---
        bool hud_on = g_visible.load();
        if (ui_checkbox(cx, cy + 2.0f, cw, 32.0f, "Show Co-op Status HUD Overlay", hud_on, a, sw, sh)) {
            g_user_toggled_hud = true;
            g_visible.store(hud_on);
        }
        ui_checkbox(cx, cy + 38.0f, cw, 32.0f, "Compact Single-Line Status Bar", g_cfg.compact_hud, a, sw, sh);
        ui_checkbox(cx, cy + 74.0f, cw, 32.0f, "Show Partner Camera Reticle & Off-Screen Distance Arrows", g_cfg.show_peer_view, a, sw, sh);
        ui_checkbox(cx, cy + 110.0f, cw, 32.0f, "Show Tactical Pings (Alt+LMB Move / Alt+RMB Enemy / Alt+MMB Defend)", g_cfg.show_pings, a, sw, sh);
        ui_checkbox(cx, cy + 146.0f, cw, 32.0f, "Show Partner Selected Unit Chevrons & Order Pulse Rings", g_cfg.show_unit_markers, a, sw, sh);
        ui_checkbox(cx, cy + 182.0f, cw, 32.0f, "Show Soft Platoon Claim Badges (Alt+T)", g_cfg.show_claims, a, sw, sh);

        // Hotkey reference box
        float hy = cy + 228.0f;
        push_rect(cx, hy, cw, 126.0f, 0.05f, 0.07f, 0.06f, 0.90f * a, sw, sh);
        push_border(cx, hy, cw, 126.0f, 1.0f, 0.30f, 0.36f, 0.28f, 0.80f * a, sw, sh);
        push_text(cx + 12.0f, hy + 10.0f, 1.25f, "QUICK HOTKEY REFERENCE", 0.94f, 0.76f, 0.28f, a, sw, sh);
        push_text(cx + 12.0f, hy + 32.0f, 1.15f, "CTRL+F8        : OPEN / CLOSE THIS CO-OP MENU", 0.86f, 0.90f, 0.84f, a, sw, sh);
        push_text(cx + 12.0f, hy + 50.0f, 1.15f, "ENTER          : FINISH DEPLOYMENT = READY UP (SHARED)", 0.86f, 0.90f, 0.84f, a, sw, sh);
        push_text(cx + 12.0f, hy + 68.0f, 1.15f, "GAME PAUSE, SPEED : SHARED WITH YOUR PARTNER", 0.86f, 0.90f, 0.84f, a, sw, sh);
        push_text(cx + 12.0f, hy + 86.0f, 1.15f, "ALT+LMB/RMB/E  : MOVE / ENEMY / DEFEND TACTICAL PING", 0.86f, 0.90f, 0.84f, a, sw, sh);
        push_text(cx + 12.0f, hy + 104.0f, 1.15f, "ALT+T          : CLAIM / RELEASE SELECTED PLATOON", 0.86f, 0.90f, 0.84f, a, sw, sh);
    }

    // Footer status / toast bar
    float fy = my + mh - 32.0f;
    push_rect(mx + 1.0f, fy, mw - 2.0f, 31.0f, 0.04f, 0.06f, 0.05f, 0.95f * a, sw, sh);
    push_rect(mx + 1.0f, fy, mw - 2.0f, 1.0f, 0.28f, 0.34f, 0.26f, 0.80f * a, sw, sh);
    if (!g_toast_msg.empty() && now < g_toast_until_ms) {
        push_text(mx + 16.0f, fy + 10.0f, 1.18f, g_toast_msg.c_str(), 0.96f, 0.82f, 0.34f, a, sw, sh);
    } else {
        push_text(mx + 16.0f, fy + 10.0f, 1.10f, "[CTRL+F8 / ESC] CLOSE MENU   |   CONFIG AUTO-SAVED TO GTMF_COOP.INI",
                  0.58f, 0.66f, 0.56f, a, sw, sh);
    }

    // Subtle crisp tactical software cursor so pointer is ALWAYS visible over the menu
    if (open) {
        float x = g_mouse_x, y = g_mouse_y;
        push_tri(x, y, x + 13.0f, y + 6.0f, x + 5.0f, y + 14.0f, 0.02f, 0.03f, 0.02f, 0.90f * a, sw, sh);
        push_tri(x + 1.0f, y + 1.0f, x + 11.0f, y + 6.0f, x + 5.5f, y + 12.0f, 0.96f, 0.82f, 0.34f, 0.98f * a, sw, sh);
    }

    g_click_pending = false;
}

// Ctrl+F8 opens the co-op menu.
bool is_menu_chord() {
    return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
}

void poll_hotkeys(const coop::HudSnapshot& snap) {
    // Only process hotkeys for the currently focused window (critical for 1-PC 2-instance testing!)
    if (g_tracked_hwnd && engine::get_real_foreground_window() != g_tracked_hwnd) {
        g_menu_key_prev = false;
        return;
    }
    // One key only: the game binds every plain function key, and pause, speed and finishing deployment are already shared
    // through the game's own controls.
    const bool menu_key = is_menu_chord();
    if (menu_key && !g_menu_key_prev) set_menu_open(!g_menu_open.load(), &snap);
    g_menu_key_prev = menu_key;
}

// Battle panel position: the default corner, or where the player dragged it. Stored as a share of the free space, so it
// stays on screen at any resolution and panel size.
void place_hud(float w, float h, float sw, float sh, float& px, float& py) {
    px = (sw - w - 56.0f > 190.0f) ? (sw - w - 56.0f) : 190.0f;
    py = 48.0f;
    if (g_cfg.hud_x >= 0 && g_cfg.hud_y >= 0) {
        px = g_cfg.hud_x * 0.001f * (sw > w ? sw - w : 0.0f);
        py = g_cfg.hud_y * 0.001f * (sh > h ? sh - h : 0.0f);
    }
    g_hud_rect = {px, py, w, h};
}

void draw_min_button(float x, float y, float h, float sw, float sh) {
    g_min_rect = {x, y, 24.0f, h};
    const bool hover = !g_menu_open.load() && g_min_rect.contains(g_mouse_x, g_mouse_y);
    push_rect(x, y, 24.0f, h, hover ? 0.24f : 0.13f, hover ? 0.28f : 0.16f, hover ? 0.18f : 0.13f, 0.94f, sw, sh);
    push_border(x, y, 24.0f, h, 1.0f, 0.78f, 0.66f, 0.30f, hover ? 1.0f : 0.68f, sw, sh);
    push_rect(x + 7.0f, y + h * 0.5f - 1.0f, 10.0f, 2.0f, 0.96f, 0.94f, 0.84f, 1.0f, sw, sh);
}

void render_hud(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    track_game_hwnd(desc.OutputWindow);
    load_menu_config();
    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
    poll_hotkeys(snap);
    if (!ensure_d3d_resources(sc)) return;

    float sw = static_cast<float>(desc.BufferDesc.Width  ? desc.BufferDesc.Width  : 1280);
    float sh = static_cast<float>(desc.BufferDesc.Height ? desc.BufferDesc.Height : 720);
    g_last_sw = sw;
    g_last_sh = sh;

    static bool s_prev_dropped = false;
    if (snap.peer_dropped_mid_battle && !s_prev_dropped) {
        show_toast("PARTNER DISCONNECTED -- RETURNED TO SINGLE-PLAYER", 12000);
    }
    s_prev_dropped = snap.peer_dropped_mid_battle;

    // Auto-open PRE-BATTLE comparison modal when Host attempts to launch while settings/mods differ!
    if (coop::LockstepManager::instance().consume_pending_prebattle_review()) {
        set_menu_open(true, &snap);
        g_menu_tab = 3;
        show_toast("SETTINGS DIFFER -- REVIEW, ADOPT OR AGREE BEFORE BATTLE!", 9000);
    }

    bool is_tac = coop::LockstepManager::instance().is_tacgame();
    bool has_plg = is_tac && plugin_host::has_plugins();
    bool show_main_menu_pill = !is_tac;
    bool show_hud_card = g_visible.load() && (snap.bridge_connected || g_user_toggled_hud);
    bool show_menu = g_menu_open.load() || g_menu_anim > 0.01f;
    bool show_drop_banner = is_tac && snap.peer_dropped_mid_battle;
    bool show_screen_toast = !show_menu && !g_toast_msg.empty() && GetTickCount64() < g_toast_until_ms;

    if (!show_main_menu_pill && !show_hud_card && !show_menu && !has_plg && !show_drop_banner && !show_screen_toast) {
        g_pill_rect = {};
        g_hud_rect = {};
        g_min_rect = {};
        return;
    }

    bool show_warn_bar = snap.version_mismatch || snap.mods_mismatch || snap.sim_opts_mismatch || snap.peer_dropped_mid_battle;
    bool show_deploy_bar = snap.lockstep_active && !snap.battle_started && !snap.desync_detected && !show_warn_bar;

    g_verts.clear();
    g_pill_rect = {};
    g_hud_rect = {};
    g_min_rect = {};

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

    // Draw diegetic 3D / 2D tactical co-op markers & attached plugin overlays underneath HUD & menu
    if (is_tac && snap.lockstep_active) {
        render_diegetic_markers(snap, sw, sh);
    }
    if (has_plg) {
        GtmfOverlayDrawV1 pdraw = make_plugin_draw(sw, sh);
        plugin_host::render_world_overlays(&pdraw, is_tac);
    }

    // Status LED color shared by pill & HUD card
    float lr = 0.90f, lg = 0.68f, lb = 0.22f; // amber = waiting
    if (snap.desync_detected || snap.peer_dropped_mid_battle) { lr = 0.96f; lg = 0.22f; lb = 0.18f; }
    else if (snap.lockstep_active)   { lr = 0.26f; lg = 0.90f; lb = 0.38f; }
    else if (snap.peer_connected)    { lr = 0.26f; lg = 0.86f; lb = 0.94f; }
    else if (!snap.bridge_connected) { lr = 0.55f; lg = 0.55f; lb = 0.55f; }

    // Main Menu (opgame): sleek clickable CO-OP launcher pill (works even on direct Steam PLAY!)
    if (show_main_menu_pill && !show_hud_card) {
        float px = 14.0f, py = 44.0f, pw = 228.0f, ph = 28.0f;
        g_pill_rect = {px, py, pw, ph};
        bool hover = !g_menu_open.load() && g_pill_rect.contains(g_mouse_x, g_mouse_y);
        push_rect(px + 2.0f, py + 2.0f, pw, ph, 0.0f, 0.0f, 0.0f, 0.45f, sw, sh);
        push_rect(px, py, pw, ph, hover ? 0.12f : 0.07f, hover ? 0.15f : 0.09f, hover ? 0.13f : 0.08f, 0.90f, sw, sh);
        push_rect(px, py, pw, 2.0f, 0.78f, 0.66f, 0.30f, hover ? 1.0f : 0.85f, sw, sh);
        push_border(px, py, pw, ph, 1.0f, hover ? 0.88f : 0.38f, hover ? 0.74f : 0.44f, hover ? 0.34f : 0.34f, 0.85f, sw, sh);
        push_rect(px + 10.0f, py + 9.0f, 10.0f, 10.0f, lr, lg, lb, 1.0f, sw, sh);
        push_text(px + 28.0f, py + 9.0f, 1.35f, "CO-OP MENU", 0.96f, 0.97f, 0.91f, 1.0f, sw, sh);
    } else if (show_hud_card && is_tac && g_cfg.hud_min) {
        // Minimized: a small tag that still says when something needs attention. Click restores it, dragging moves it.
        const bool differ = show_deploy_bar && diag_capture::unit_match().differ;
        const char* tag = snap.desync_detected ? "DESYNC" : snap.peer_dropped_mid_battle ? "PARTNER LEFT" : show_warn_bar ? "WARNING"
                        : differ ? "SQUADS DIFFER" : show_deploy_bar ? (snap.local_deploy_ready ? "READY" : "READY UP")
                        : snap.paused ? "PAUSED" : "CO-OP";
        const float pw = 38.0f + measure_text_width(tag, 1.25f), ph = 26.0f;
        float px, py;
        place_hud(pw, ph, sw, sh, px, py);
        const bool hover = !g_menu_open.load() && g_hud_rect.contains(g_mouse_x, g_mouse_y);
        push_rect(px, py, pw, ph, hover ? 0.13f : 0.07f, hover ? 0.16f : 0.09f, hover ? 0.13f : 0.08f, 0.88f, sw, sh);
        push_border(px, py, pw, ph, 1.0f, 0.56f, 0.64f, 0.44f, hover ? 1.0f : 0.80f, sw, sh);
        push_rect(px + 10.0f, py + 8.0f, 10.0f, 10.0f, lr, lg, lb, 1.0f, sw, sh);
        push_text(px + 28.0f, py + 8.0f, 1.25f, tag, 0.95f, 0.97f, 0.91f, 1.0f, sw, sh);
    } else if (show_hud_card) {
        // In tacgame, anchor top-right clear of top toolbar (y<40), right-edge icons (54px),
        // AND the left-hand Unit Info Panel (x<180)! In opgame, keep top-left.
        float card_w = (g_cfg.compact_hud && !snap.desync_detected && !show_deploy_bar && !show_warn_bar) ? 492.0f : 564.0f;
        const float card_h = card_w < 500.0f ? 30.0f : (snap.desync_detected || show_deploy_bar || show_warn_bar) ? 102.0f : 76.0f;
        float px = 12.0f, py = 44.0f;
        if (is_tac) {
            place_hud(card_w, card_h, sw, sh, px, py);
        }
        if (g_cfg.compact_hud && !snap.desync_detected && !show_deploy_bar && !show_warn_bar) {
            float pw = 492.0f, ph = 30.0f;
            push_rect(px + 2.0f, py + 2.0f, pw, ph, 0.0f, 0.0f, 0.0f, 0.45f, sw, sh);
            push_rect(px, py, pw, ph, 0.07f, 0.09f, 0.08f, 0.88f, sw, sh);
            push_rect(px, py, pw, 2.0f, 0.56f, 0.64f, 0.44f, 0.95f, sw, sh);
            push_border(px, py, pw, ph, 1.0f, 0.35f, 0.40f, 0.30f, 0.85f, sw, sh);
            push_rect(px + 10.0f, py + 10.0f, 10.0f, 10.0f, lr, lg, lb, 1.0f, sw, sh);
            char cline[128];
            snprintf(cline, sizeof(cline), "CO-OP [%s] %s RTT:%ums T:%u %.1fx %s",
                     snap.bridge_connected ? (snap.is_host ? "H" : "C") : "SP",
                     snap.peer_connected ? (snap.peer_name.empty() ? "LINKED" : snap.peer_name.c_str()) : "WAIT",
                     snap.rtt_ms, snap.current_turn, snap.speed_x100 / 100.0f,
                     snap.paused ? "[PAU]" : "");
            push_text(px + 26.0f, py + 10.0f, 1.25f, cline, 0.94f, 0.96f, 0.90f, 1.0f, sw, sh);
            g_pill_rect = {px + pw - 96.0f, py + 4.0f, 90.0f, 22.0f};
            bool h = !g_menu_open.load() && g_pill_rect.contains(g_mouse_x, g_mouse_y);
            push_rect(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h,
                      h ? 0.24f : 0.14f, h ? 0.28f : 0.17f, h ? 0.20f : 0.14f, 0.95f, sw, sh);
            push_border(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h, 1.0f,
                        0.78f, 0.66f, 0.30f, h ? 1.0f : 0.70f, sw, sh);
            push_text_centered(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h, 1.10f, "MENU",
                               0.96f, 0.94f, 0.84f, 1.0f, sw, sh);
        } else {
            float pw = 564.0f;
            float ph = (snap.desync_detected || show_deploy_bar || show_warn_bar) ? 102.0f : 76.0f;

            // Subtle drop shadow + dark military slate card + olive/brass header accent
            push_rect(px + 3.0f, py + 3.0f, pw, ph, 0.0f, 0.0f, 0.0f, 0.45f, sw, sh);
            push_rect(px, py, pw, ph, 0.07f, 0.09f, 0.08f, 0.88f, sw, sh);
            push_rect(px, py, pw, 2.0f, 0.56f, 0.64f, 0.44f, 0.95f, sw, sh);
            push_border(px, py, pw, ph, 1.0f, 0.35f, 0.40f, 0.30f, 0.85f, sw, sh);
            push_rect(px + 12.0f, py + 12.0f, 10.0f, 10.0f, lr, lg, lb, 1.0f, sw, sh);

            char line1[128], line2[128], line3[128], line4[128];
            snprintf(line1, sizeof(line1), "GTMF CO-OP [%s]  %s",
                     snap.bridge_connected ? (snap.is_host ? "HOST" : "CLIENT") : "SP/OFFLINE",
                     snap.status_line.c_str());
            snprintf(line2, sizeof(line2), "PEER:%s  RTT:%ums  D:%u  TURN:%u  SPD:%.1fx %s",
                     snap.peer_connected ? (snap.peer_name.empty() ? "LINKED" : snap.peer_name.c_str()) : "NONE",
                     snap.rtt_ms, snap.effective_delay, snap.current_turn, snap.speed_x100 / 100.0f,
                     snap.paused ? "[PAUSED]" : (snap.stalled ? "[SYNCING]" : ""));
            snprintf(line3, sizeof(line3), "SEED:%08X DT1:%08X ORD:%u/%u [CTRL+F8 MENU  ALT+CLK PING]",
                     snap.battle_seed, snap.last_dt1_hash, snap.orders_sent, snap.orders_executed);

            push_text(px + 28.0f, py + 10.0f, 1.40f, line1, 0.95f, 0.97f, 0.91f, 1.0f, sw, sh);
            push_text(px + 12.0f, py + 32.0f, 1.25f, line2, 0.80f, 0.86f, 0.76f, 1.0f, sw, sh);
            push_text(px + 12.0f, py + 52.0f, 1.12f, line3, 0.64f, 0.72f, 0.60f, 1.0f, sw, sh);

            // Clickable menu button integrated neatly at top-right of HUD card
            g_pill_rect = {px + pw - 96.0f, py + 6.0f, 88.0f, 20.0f};
            bool h = !g_menu_open.load() && g_pill_rect.contains(g_mouse_x, g_mouse_y);
            push_rect(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h,
                      h ? 0.24f : 0.13f, h ? 0.28f : 0.16f, h ? 0.18f : 0.13f, 0.94f, sw, sh);
            push_border(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h, 1.0f,
                        0.78f, 0.66f, 0.30f, h ? 1.0f : 0.68f, sw, sh);
            push_text_centered(g_pill_rect.x, g_pill_rect.y, g_pill_rect.w, g_pill_rect.h, 1.05f, "MENU",
                               0.96f, 0.94f, 0.84f, 1.0f, sw, sh);

            if (snap.version_mismatch) {
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.58f, 0.08f, 0.08f, 0.96f, sw, sh);
                push_text(px + 14.0f, py + 77.0f, 1.25f, "CO-OP VERSION MISMATCH -- UPDATE BOTH PCS!", 1.0f, 0.94f, 0.94f, 1.0f, sw, sh);
            } else if (snap.peer_dropped_mid_battle) {
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.44f, 0.24f, 0.08f, 0.96f, sw, sh);
                push_text(px + 14.0f, py + 77.0f, 1.20f, "PARTNER DISCONNECTED -- NOW PLAYING SINGLE-PLAYER", 1.0f, 0.95f, 0.84f, 1.0f, sw, sh);
            } else if (snap.desync_detected) {
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.58f, 0.08f, 0.08f, 0.96f, sw, sh);
                snprintf(line4, sizeof(line4), "DESYNC T%u  HOST:%08X  CLIENT:%08X",
                         snap.desync_turn, snap.desync_host_hash, snap.desync_client_hash);
                const std::string why = diag_capture::hud_text();
                if (!why.empty()) snprintf(line4, sizeof(line4), "DESYNC -- %s", why.c_str());
                push_text(px + 14.0f, py + 77.0f, 1.35f, line4, 1.0f, 0.94f, 0.94f, 1.0f, sw, sh);
            } else if (snap.mods_mismatch) {
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.48f, 0.28f, 0.06f, 0.96f, sw, sh);
                push_text(px + 14.0f, py + 77.0f, 1.18f,
                          is_tac ? "USER MOD MISMATCH -- MATCH MODS ON BOTH PCS!"
                                 : "USER MOD MISMATCH -- OPEN CO-OP MENU TO REVIEW!",
                          1.0f, 0.95f, 0.82f, 1.0f, sw, sh);
            } else if (snap.sim_opts_mismatch) {
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, 0.48f, 0.28f, 0.06f, 0.96f, sw, sh);
                push_text(px + 14.0f, py + 77.0f, 1.18f,
                          is_tac ? "SIM OPTIONS DIFFER -- SYNC IN PRE-BATTLE TAB!"
                                 : "SIM OPTIONS DIFFER -- OPEN CO-OP MENU TO COMPARE & SYNC!",
                          1.0f, 0.95f, 0.82f, 1.0f, sw, sh);
            } else if (show_deploy_bar) {
                bool host_rdy   = snap.is_host ? snap.local_deploy_ready : snap.peer_deploy_ready;
                bool client_rdy = snap.is_host ? snap.peer_deploy_ready  : snap.local_deploy_ready;
                float br = snap.local_deploy_ready ? 0.14f : 0.24f;
                float bg = snap.local_deploy_ready ? 0.34f : 0.22f;
                float bb = snap.local_deploy_ready ? 0.16f : 0.10f;
                push_rect(px + 8.0f, py + 72.0f, pw - 16.0f, 22.0f, br, bg, bb, 0.94f, sw, sh);
                const bool differ = diag_capture::unit_match().differ;
                snprintf(line4, sizeof(line4), "%s: HOST[%s] CLIENT[%s]  [%s]",
                         differ ? "SQUADS DIFFER, READY x2 FORCES" : "BOTH ARRANGE TROOPS",
                         host_rdy ? "READY" : "WAIT",
                         client_rdy ? "READY" : "WAIT",
                         snap.local_deploy_ready ? "UNREADY" : "READY UP");
                push_text(px + 14.0f, py + 77.0f, 1.25f, line4, 0.96f, 0.96f, 0.88f, 1.0f, sw, sh);
            }
        }
    }

    if (is_tac && show_hud_card && !g_cfg.hud_min) {
        const bool one_line = g_hud_rect.h < 40.0f;
        draw_min_button(g_hud_rect.x + g_hud_rect.w - 126.0f, g_hud_rect.y + (one_line ? 4.0f : 6.0f), one_line ? 22.0f : 20.0f, sw, sh);
    }

    // Unmistakable top-center disconnect banner (visible even when the HUD is hidden!)
    if (show_drop_banner && !show_menu) {
        float pulse = 0.65f + 0.35f * sinf(static_cast<float>(GetTickCount64() % 1200ULL) * (6.283185f / 1200.0f));
        const char* btxt = "PARTNER DISCONNECTED -- NOW PLAYING SINGLE-PLAYER (START FRESH BATTLE FOR CO-OP)";
        float bw = (sw - 120.0f < 740.0f) ? (sw - 120.0f) : 740.0f;
        if (bw < 320.0f) bw = 320.0f;
        float bh = 32.0f;
        float bx = (sw - bw) * 0.5f;
        float by = 156.0f;
        push_rect(bx + 3.0f, by + 3.0f, bw, bh, 0.0f, 0.0f, 0.0f, 0.55f, sw, sh);
        push_rect(bx, by, bw, bh, 0.44f, 0.10f, 0.06f, 0.94f, sw, sh);
        push_border(bx, by, bw, bh, 2.0f, 1.0f, 0.45f * pulse + 0.25f, 0.18f, 0.98f, sw, sh);
        push_text_centered(bx, by, bw, bh, 1.25f, btxt, 1.0f, 0.95f, 0.88f, 1.0f, sw, sh);
    } else if (show_screen_toast) {
        float tw = measure_text_width(g_toast_msg.c_str(), 1.22f) + 28.0f;
        if (tw > sw - 80.0f) tw = sw - 80.0f;
        float th = 28.0f;
        float tx = (sw - tw) * 0.5f;
        float ty = 156.0f;
        push_rect(tx + 2.0f, ty + 2.0f, tw, th, 0.0f, 0.0f, 0.0f, 0.48f, sw, sh);
        push_rect(tx, ty, tw, th, 0.09f, 0.11f, 0.09f, 0.92f, sw, sh);
        push_border(tx, ty, tw, th, 1.0f, 0.86f, 0.68f, 0.28f, 0.90f, sw, sh);
        push_text_centered(tx, ty, tw, th, 1.22f, g_toast_msg.c_str(), 0.98f, 0.92f, 0.64f, 1.0f, sw, sh);
    }

    // Draw interactive In-Game Co-op Menu modal on top of everything
    render_ingame_menu(snap, sw, sh);

    if (g_verts.empty()) return;

    // Create transient RTV for this frame's backbuffer and release right after Draw()
    // so we NEVER hold a backbuffer reference across IDXGISwapChain::ResizeBuffers!
    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* frame_rtv = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) return;
    HRESULT hr_rtv = g_dev->CreateRenderTargetView(bb, nullptr, &frame_rtv);
    bb->Release();
    if (FAILED(hr_rtv) || !frame_rtv) return;

    // Upload vertices
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        frame_rtv->Release();
        return;
    }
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
    ID3D11ShaderResourceView* prev_srv = nullptr;
    ID3D11SamplerState* prev_samp = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY prev_topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    g_ctx->VSGetShader(&prev_vs, nullptr, nullptr);
    g_ctx->PSGetShader(&prev_ps, nullptr, nullptr);
    g_ctx->PSGetShaderResources(0, 1, &prev_srv);
    g_ctx->PSGetSamplers(0, 1, &prev_samp);
    g_ctx->IAGetInputLayout(&prev_il);
    g_ctx->IAGetPrimitiveTopology(&prev_topo);

    // Draw overlay
    D3D11_VIEWPORT vp{0.0f, 0.0f, sw, sh, 0.0f, 1.0f};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->OMSetRenderTargets(1, &frame_rtv, nullptr);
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
    if (g_font_srv)  g_ctx->PSSetShaderResources(0, 1, &g_font_srv);
    if (g_font_samp) g_ctx->PSSetSamplers(0, 1, &g_font_samp);
    g_ctx->Draw(static_cast<UINT>(g_verts.size()), 0);

    // Restore D3D11 state & release transient backbuffer RTV
    g_ctx->OMSetRenderTargets(1, &prev_rtv, prev_dsv);
    frame_rtv->Release();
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
    g_ctx->PSSetShaderResources(0, 1, &prev_srv);
    if (prev_srv) prev_srv->Release();
    g_ctx->PSSetSamplers(0, 1, &prev_samp);
    if (prev_samp) prev_samp->Release();
    g_ctx->IASetInputLayout(prev_il);
    if (prev_il) prev_il->Release();
    g_ctx->IASetPrimitiveTopology(prev_topo);
}

void __fastcall Detour_RenderPrePresent(void* render_d3d11) {
    auto orig = reinterpret_cast<RenderPrePresent_t>(g_hk_pre_present.trampoline);
    orig(render_d3d11);
    if (render_d3d11) {
        auto* sc = *reinterpret_cast<IDXGISwapChain**>(reinterpret_cast<uintptr_t>(render_d3d11) + 0x50);
        if (sc) render_hud(sc);
    }
}

} // namespace

bool init() {
    if (g_hk_pre_present.installed) return true;
    // Hook basic_render.codelib's own pre-Present helper (+0x86680) instead of mutating
    // dxgi.dll's IDXGISwapChain vtable — 100% invisible to Steam Overlay (gameoverlayrenderer64.dll)
    // so it can NEVER trigger recursive Present/ResizeBuffers stack overflows in opgame or tacgame!
    HMODULE h_rend = GetModuleHandleA("basic_render.codelib");
    if (!h_rend) {
        LOG_WARN("D3D11 overlay init: basic_render.codelib not loaded");
        return false;
    }
    auto* target = reinterpret_cast<uint8_t*>(h_rend) + BASIC_RENDER_PRE_PRESENT_RVA;
    static const uint8_t kExpected[11] = {0x48,0x8B,0xC4, 0x57, 0x48,0x81,0xEC,0x90,0x03,0x00,0x00};
    if (memcmp(target, kExpected, sizeof(kExpected)) != 0) {
        LOG_WARN("D3D11 overlay init: basic_render+0x86680 prologue mismatch");
        return false;
    }
    bool ok = hook::install_inline(g_hk_pre_present, target, reinterpret_cast<void*>(&Detour_RenderPrePresent), 18);
    LOG_INFO("D3D11 overlay basic_render+0x86680 hook installed (Steam-Overlay-safe): %s", ok ? "OK" : "FAILED");
    return ok;
}

void ensure_hwnd_tracked_early() {
    if (g_tracked_hwnd) return;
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
        track_game_hwnd(ctx.found);
    }
}

bool is_menu_open() {
    return g_menu_open.load();
}

bool is_dragging_panel() {
    return g_hud_press;
}

bool handle_wnd_msg(void* hwnd_ptr, unsigned int msg, uintptr_t wp, intptr_t lp) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    if (!hwnd) return false;

    auto map_mouse = [&](intptr_t lparam, float& ox, float& oy) {
        int raw_x = static_cast<int>(static_cast<short>(LOWORD(static_cast<DWORD>(lparam))));
        int raw_y = static_cast<int>(static_cast<short>(HIWORD(static_cast<DWORD>(lparam))));
        RECT crc{};
        if (GetClientRect(hwnd, &crc) && (crc.right - crc.left) > 0 && (crc.bottom - crc.top) > 0) {
            ox = static_cast<float>(raw_x) * (g_last_sw / static_cast<float>(crc.right - crc.left));
            oy = static_cast<float>(raw_y) * (g_last_sh / static_cast<float>(crc.bottom - crc.top));
        } else {
            ox = static_cast<float>(raw_x);
            oy = static_cast<float>(raw_y);
        }
    };

    if (msg == WM_MOUSEMOVE) {
        map_mouse(lp, g_mouse_x, g_mouse_y);
        if (g_hud_press && !(wp & MK_LBUTTON)) { // released outside the window
            if (g_hud_moved) save_menu_config();
            g_hud_press = false;
        }
        if (g_hud_press) {
            if (fabsf(g_mouse_x - g_press_x) + fabsf(g_mouse_y - g_press_y) > 6.0f) g_hud_moved = true;
            if (g_hud_moved) {
                auto share = [](float at, float room) {
                    const float v = room > 1.0f ? at / room : 0.0f;
                    return static_cast<int>((v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v) * 1000.0f + 0.5f);
                };
                g_cfg.hud_x = share(g_mouse_x - g_grab_x, g_last_sw - g_hud_rect.w);
                g_cfg.hud_y = share(g_mouse_y - g_grab_y, g_last_sh - g_hud_rect.h);
            }
            return true;
        }
        return g_menu_open.load();
    }

    // Clicking the CO-OP launcher pill opens the menu cleanly without clicking through to the game
    if (!g_menu_open.load()) {
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
            float mx = 0, my = 0;
            map_mouse(lp, mx, my);
            if (g_pill_rect.contains(mx, my)) {
                if (msg == WM_LBUTTONDOWN) {
                    auto snap = coop::LockstepManager::instance().get_hud_snapshot();
                    set_menu_open(true, &snap);
                }
                return true;
            }
            if (msg == WM_LBUTTONDOWN && g_hud_rect.contains(mx, my)) {
                if (g_min_rect.contains(mx, my)) {
                    g_cfg.hud_min = true;
                    save_menu_config();
                    return true;
                }
                g_hud_press = true;
                g_hud_moved = false;
                g_press_x = mx;
                g_press_y = my;
                g_grab_x = mx - g_hud_rect.x;
                g_grab_y = my - g_hud_rect.y;
                return true;
            }
            if (msg == WM_LBUTTONUP && g_hud_press) {
                g_hud_press = false;
                if (!g_hud_moved && g_cfg.hud_min) g_cfg.hud_min = false; // a plain click restores the panel
                save_menu_config();
                return true;
            }
        }
        if (msg == WM_KEYDOWN && wp == VK_F8 && (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
            if (g_menu_key_prev) return true;
            auto snap = coop::LockstepManager::instance().get_hud_snapshot();
            set_menu_open(true, &snap);
            g_menu_key_prev = true;
            return true;
        }
        return false;
    }

    // Menu is OPEN: consume mouse & keyboard input so nothing leaks into the game behind it!
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            map_mouse(lp, g_mouse_x, g_mouse_y);
            g_mouse_down = true;
            g_click_pending = true;
            g_click_x = g_mouse_x;
            g_click_y = g_mouse_y;
            return true;
        }
        case WM_LBUTTONUP: {
            map_mouse(lp, g_mouse_x, g_mouse_y);
            g_mouse_down = false;
            return true;
        }
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL:
            return true;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const bool chord = wp == VK_F8 && (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            if (chord && g_menu_key_prev) return true; // key still held from opening it
            if (wp == VK_ESCAPE || chord) {
                set_menu_open(false);
                g_menu_key_prev = chord;
                return true;
            }
            if (wp == VK_TAB && g_menu_tab == 0) {
                g_active_field = (g_active_field + 1) % 3;
                return true;
            }
            if (wp == VK_RETURN) {
                if (g_active_field != -1) {
                    save_menu_config();
                    g_active_field = -1;
                }
                return true;
            }
            if (wp == 'V' && ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0)) {
                paste_clipboard_into_active_field();
                return true;
            }
            if (wp == VK_BACK && g_active_field >= 0 && g_active_field <= 2) {
                std::string& dst = (g_active_field == 0) ? g_cfg.player_name
                                 : (g_active_field == 1) ? g_cfg.host_ip
                                 : g_cfg.port_str;
                if (!dst.empty()) {
                    dst.pop_back();
                    save_menu_config();
                }
                return true;
            }
            return true;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP:
            return true;

        case WM_CHAR: {
            if (g_active_field >= 0 && g_active_field <= 2) {
                char c = static_cast<char>(wp);
                std::string& dst = (g_active_field == 0) ? g_cfg.player_name
                                 : (g_active_field == 1) ? g_cfg.host_ip
                                 : g_cfg.port_str;
                size_t max_len = (g_active_field == 0) ? 24 : (g_active_field == 1 ? 45 : 5);
                if (dst.size() < max_len) {
                    bool ok = false;
                    if (g_active_field == 2) ok = (c >= '0' && c <= '9');
                    else if (g_active_field == 1) ok = ((c >= '0' && c <= '9') || c == '.' || c == ':' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-');
                    else ok = (c >= 32 && c <= 126 && c != '"');
                    if (ok) {
                        dst.push_back(c);
                        save_menu_config();
                    }
                }
            }
            return true;
        }
        default:
            break;
    }
    return false;
}

void shutdown() {
    hook::remove_inline(g_hk_pre_present);
    release_all_d3d();
}

} // namespace gtmf::overlay
