# Graviteam Tactics: Mius-Front — 2-Player Co-op Mod

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE) ![Status: Early WIP](https://img.shields.io/badge/Status-Early%20WIP-orange.svg)

> [!WARNING]
> **Early Work-in-Progress (WIP):** This mod is in active early development. Expect rough edges, bugs, and frequent changes as features are tested and refined. Please back up any important campaign saves before use and report issues on the [Issues](https://github.com/propst-design/gtmf-coop/issues) page.

Non-invasive 2-player deterministic lockstep Co-op (same side vs. AI) for **Graviteam Tactics: Mius-Front** supporting both **Quick Battle (Skirmish)** and **Campaign Co-op** (`opgame -> tacgame -> opgame`) over LAN or WAN — with a built-in **In-Game Co-op Control Menu (`Ctrl+F8`)** and **Diegetic Tactical Markers**.

Zero vanilla game files are permanently modified. Single-Player works completely normally when offline.

---

## Install (Ready-to-Play Release)

1. Download **`gtmf-coop-v0.6.0.zip`** from the [Releases](../../releases) page.
2. Extract its contents directly into your **`Graviteam Tactics Mius-Front`** game folder (the folder containing `starter_x64.exe`).
3. Click **Play** in Steam as normal!

> **DLC Compatibility**: Players do **not** need identical DLC libraries — you only both need the specific DLC required for the operation/battle you choose to play. Base-game 1943 WW2 Mius-Front battles work for everyone with zero DLC.

---

## Quick Start (2 PCs across WAN / LAN — In-Game Menu)

No batch scripts required — launch straight from Steam!

- **Networking**: Forward **TCP port `27055`** on the Host's router, **or** connect both PCs via **Tailscale / ZeroTier / Radmin VPN**.
- **Host**:
  1. Launch **Graviteam Tactics: Mius-Front** from Steam.
  2. Click **`CO-OP MENU`** (top-left) or press **`Ctrl+F8`**.
  3. Set your **Player Name** and **Delay** (`2` for LAN, `4` for WAN), then click **`HOST CO-OP`**.
  4. Start any **Quick Battle (Skirmish)** or play your **Campaign** operational turn and enter a tactical battle — your partner automatically receives the synced battle package and joins in lockstep!
  5. When the tactical battle finishes, Host returns cleanly to the Campaign operational map with full battle results preserved.
- **Client**:
  1. Launch **Graviteam Tactics: Mius-Front** from Steam.
  2. Click **`CO-OP MENU`** or press **`Ctrl+F8`**.
  3. Enter (or click **`PASTE IP`** for) the Host's IP address, choose matching **Delay**, and click **`JOIN CO-OP`**.
  4. Wait on the menu — as soon as the Host starts a battle, your game automatically receives the battle and launches into tactical combat in sync!

### Optional: 1-PC Dual-Instance Testing
- Run **`gtmf_coop\launch_1pc_test.bat`** to test two auto-sized side-by-side windows (`[1]` Menu, `[2]` Instant Battle, `[3]` Fullscreen Alt-Tab).

---

## In-Game Co-op Controls

| Key | Action |
|---|---|
| **`Ctrl + F8`** | Open / Close the **In-Game Co-op Control Menu** (`SESSION`, `PRE-BATTLE`, `BATTLE`, `MARKERS & HUD`). |
| **`Enter`** | Finish deployment (the game's own key or button) = **Deploy Ready**. Battle starts synchronously once both players are ready and their squads match. |
| **Game pause / speed keys** | The game's own pause (`Enter`) and speed (`F11`) controls apply to both players. |
| **`Alt + Left Click`** | Drop a **MOVE / LOOK** tactical ping (cyan) visible in both 3D view & 2D tactical map (`M`), with off-screen directional arrow. |
| **`Alt + Right Click`** | Drop an **ENEMY / ALERT** tactical ping (red-amber) visible on both screens. |
| **`Alt + Middle Click` / `Alt + E`** | Drop a **DEFEND / SUPPORT** tactical ping (emerald) visible on both screens. |
| **`Alt + T`** | Toggle soft **Platoon Claim** badge (`[H] HOST` / `[C] CLIENT`) on your currently selected platoon(s). |

**Units move smoothly between simulation turns:** co-op simulates 20 times a second, and each PC draws vehicles, soldiers, running tank tracks, shells, tracers with their smoke trails, and a camera that follows a unit gliding between those turns. This only changes what is drawn, so it cannot affect sync and the two players may set it differently. They are shown up to one turn (about 50 ms) late. To turn it off, set `smooth_units=0` under `[ui]` in `gtmf_coop.ini`.

**Deployment is shared:** either player can place, turn and arrange squads (including the formation, ambush, turn and mount/dismount controls), and both see every move. Before the battle starts, the mod checks that every unit stands in the same place on both PCs. If not, the start is held and the HUD says `SQUADS DIFFER`; move the squads concerned, or have both players ready up again to start anyway (not recommended: the battle will probably be out of sync from the start).

Both players share command of the same side vs. AI, have completely independent cameras and 2D tactical map (`M`) views, and automatically see diegetic markers for each other's camera reticle, selected units, recent orders, claimed platoons, and tactical pings (all individually toggleable in the `MARKERS & HUD` tab of the co-op menu).

---

## Known Issues

*Last updated for v0.6.0 beta (Dec 27 2026 game version).*

**Current limits**
- **Two-PC testing is thin, but it does work.** On v0.4.7, two players on separate PCs played for about 10 minutes in sync before a desync, which was traced to a bug in how orders were shared and fixed in v0.4.8. v0.4.8 itself has only been tested with two copies of the game on one PC so far.
- **Long battles, heavy losses and aircraft** have had little testing.
- **A desynced battle cannot recover.** Save the desync reports, then start a new battle.
- **Avoid pausing if you can.** In another two-PC battle on v0.4.7, the game desynced at the moment it was unpaused, after about 6 minutes of fighting. v0.4.8 fixes the likely cause, but that is not proven.
- **v0.6.0 is a beta, tested only with two copies of the game on one PC.** Aircraft, playing a battle to its end and saving campaign results have not been tested, so back up your campaign saves first. It now runs battles in the deterministic mode the game gained on Dec 27 2026, and fixes a game bug that let orders without options (speed, formation) behave differently on the two PCs.

**Common mistakes**
- **Different versions:** both players need the same co-op version. v0.6.0 cannot connect to older ones.
- **Different mods or settings:** both should match before you start. The co-op menu warns about differences, and since v0.4.9 it also compares the files inside each addon and DLL mods, and names what differs. It does not compare mods' `.ini` settings. Matching mods can still desync: most community mods have not been tested in co-op.
- **Dragging squads in deployment:** dragging does nothing. Select a squad or platoon, then **right-click** a square in your own zone. Blue squares are the enemy's zone. If right-clicking does nothing, press `M` once.
- **`SQUADS DIFFER`:** do not start anyway. Move the squads concerned, or restart the battle.

Found something else? Please use the [bug report form](https://github.com/propst-design/gtmf-coop/issues/new?template=bug_report.yml). If you are curious why these battles desync, or want to help, read [docs/PITFALLS.md](docs/PITFALLS.md).

---

## If the Game Desyncs

Every co-op battle writes a short plain-text report on both PCs:

`Graviteam Tactics Mius-Front\gtmf_coop\logs\desync_report_slot0.txt`

It compares the two PCs (CPU, game build, plugins, maths results), then every turn compares squads, vehicles, soldiers and random numbers, including during deployment. It names the first thing that differed and the turn it happened. One player's report is enough to start with, and both are better (the joiner's is `desync_report_slot1.txt`). **Copy it before the next battle, which overwrites it.** Both PCs need v0.1.9 or newer for the report, and both need v0.2.0 or newer to play together, because older versions do not understand shared deployment.

---

## Building from Source

Requires Visual Studio 2019+ x64 Build Tools (`cl.exe`):

```bat
cd gtmf_coop
build.bat
```

Outputs `dinput8.dll` and `gtmf_coop_bridge.exe` into `gtmf_coop\build\` and copies them into the parent game root folder.

`build.bat --no-install` builds without touching the game folder. `build.bat --self-test` builds a version into `build\selftest\` that plays by itself (orders, pauses and speed changes) for sync tests; never give that one to players.

---

**Different CPUs:** the game uses fast approximate maths instructions whose results differ between AMD and Intel. In co-op, the mod replaces all 626 of them in the battle code with exact maths, so both PCs calculate the same battle. This happens in memory only; no game file changes.

## Configuration (`gtmf_coop.ini`)

Automatically managed by the in-game co-op menu (stored in the game root next to `gtmf_coop_bridge.exe`):
- `[coop]`: `host_ip`, `port` (default `27055`), `player_name`, `step_ms` (`50`), `input_delay` (`2` LAN / `4` WAN), `slot` (`0`).
- `[ui]`: `show_peer_view`, `show_pings`, `show_unit_markers`, `show_claims`, `compact_hud`.

---

## Troubleshooting & Clean Uninstall

- **Logs**: Written to `gtmf_coop\logs\` (`bridge_slot*.log`, `mod_slot*.log`). **Before posting them publicly:** both can contain player names, and in v0.4.8 and older the joiner's `mod_slot*.log` can contain the host's IP address. `gtmf_coop.ini` holds both too. The desync reports contain neither.
- **Single-Player**: Launch the game normally through Steam without clicking Host/Join. The mod stays dormant, preserves full native multithreading, and keeps the HUD hidden.
- **Plugin Host ABI v1**: Exposes a generic runtime C ABI (`gtmf_coop_get_plugin_api`) so independent gameplay mods can optionally share engine hooks and sync custom events over lockstep without interfering with Co-op.
- **Clean Uninstall**: Run **`uninstall_coop.bat`** (or `gtmf_coop\uninstall.bat`) or simply delete `dinput8.dll`, `gtmf_coop_bridge.exe`, and `gtmf_coop.ini` from your game folder.

---

## License

This project is open source under the [MIT License](LICENSE). Community mod, not affiliated with Graviteam.
