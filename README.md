# Graviteam Tactics: Mius-Front — 2-Player Co-op Mod

Non-invasive 2-player deterministic lockstep Co-op (same side vs. AI) for **Graviteam Tactics: Mius-Front** supporting both **Quick Battle (Skirmish)** and **Campaign Co-op** (`opgame -> tacgame -> opgame`) over LAN or WAN.

Zero vanilla game files are permanently modified.

---

## Quick Start

### 1. Test on 1 PC (2 side-by-side windows)
1. Double-click **`gtmf_coop\launch_1pc_test.bat`**.
2. Choose:
   - **`[1]` Campaign / Quick Battle Menu**: Opens the Host menu on the left. Pick any Quick Battle or Campaign tactical battle — the Client window automatically receives the battle and launches on the right!
   - **`[2]` Instant Side-by-Side Battle**: Immediately launches both Host and Client into the most recent battle (`tacgame_image.cfgpack`).
3. Once both windows finish loading into Deployment, press **`F8`** in each window (or click the game's Start Battle button in each window) to ready up and start combat synchronously.

### 2. Play on 2 PCs across WAN / LAN
Both players must have the **same game version and DLC/mods** and copy `dinput8.dll`, `gtmf_coop_bridge.exe`, `gtmf_coop.ini`, and `gtmf_coop\launch_*.bat` into their game folder (or run `gtmf_coop\build.bat`).

- **Networking**: Forward **TCP port `27055`** on the Host's router, **or** connect both PCs via **ZeroTier / Tailscale / Radmin VPN**.
- **Host**:
  1. Run **`gtmf_coop\launch_host.bat`** (choose delay `2` for LAN, `4` for WAN).
  2. Wait until the Host Bridge console prints `[NET] Peer TCP connected!`.
  3. Start any **Quick Battle** or play your **Campaign** operational turn and enter a tactical battle — your partner automatically receives the synced battle package and joins in lockstep!
  4. When the tactical battle finishes, Host returns cleanly to the Campaign operational map with full battle results preserved.
- **Client**:
  1. Run **`gtmf_coop\launch_client.bat`** and enter the Host's IP (or save `host_ip=...` in `gtmf_coop.ini`).
  2. Leave the Client Bridge console open — tactical battles launch automatically whenever the Host starts one!

---

## In-Game Co-op Controls

| Key | Action |
|---|---|
| **`F8`** | Toggle **Deploy Ready** during deployment (or click native Start Battle). Battle begins synchronously once both Host and Client are ready. |
| **`F9`** | Show / Hide the Co-op HUD overlay (hidden automatically in offline Single-Player). |
| **`F10`** | Toggle **Co-op Pause** (native game Pause / `Enter` / `F11` also syncs automatically). |
| **`Ctrl + F10`** | Cycle **Co-op Game Speed** (`0.5x` / `1.0x` / `2.0x`). Native `+`/`-` speed controls also sync. |
| **`Alt + Left Click`** | Drop a **MOVE / LOOK** tactical ping (cyan) visible in both 3D view & 2D tactical map (`M`), with off-screen directional arrow. |
| **`Alt + Right Click`** | Drop an **ENEMY / ALERT** tactical ping (red-amber) visible on both screens. |
| **`Alt + Middle Click` / `Alt + E`** | Drop a **DEFEND / SUPPORT** tactical ping (emerald) visible on both screens. |
| **`Alt + T`** | Toggle soft **Platoon Claim** badge (`[H] HOST` / `[C] CLIENT`) on your currently selected platoon(s). |

Both players share command of the same side vs. AI, have completely independent cameras and 2D tactical map (`M`) views, and automatically see diegetic markers for each other's camera reticle, selected units, recent orders, claimed platoons, and tactical pings.

---

## Configuration (`gtmf_coop.ini`)

Located in the game root folder next to `gtmf_coop_bridge.exe`:
- `host_ip`: Default Host IP for `launch_client.bat`.
- `port`: TCP port (default `27055`).
- `player_name`: Name shown on your partner's Co-op HUD.
- `step_ms`: Lockstep tick size in ms (default `50` = 20 Hz).
- `input_delay`: Lockstep input buffer in turns (`2` = 100 ms for LAN; `4` = 200 ms for WAN).

---

## Troubleshooting & Uninstall

- **Logs**: Written to `gtmf_coop\logs\` (`bridge_slot*.log`, `mod_slot*.log`).
- **Single-Player**: Launch the game normally through Steam (without running a Bridge). The mod stays dormant, keeps full multi-threading, and hides the HUD.
- **Clean Uninstall**: Run **`gtmf_coop\uninstall.bat`** to remove `dinput8.dll` and `gtmf_coop_bridge.exe` and restore any `.sp_backup` file.
