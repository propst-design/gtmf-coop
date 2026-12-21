# GTMF Co-op Mod (Graviteam Tactics: Mius-Front)

Deterministic lockstep Co-op multiplayer mod for **Graviteam Tactics: Mius-Front** (`GRAVITECH3 ver. 6.00`, x64, Build Sep 20 2024).

## Architecture
- **`dinput8.dll`** (non-invasive proxy in game root): forwards `DirectInput8Create` to `System32\dinput8.dll`, hooks GRAVITECH3's built-in `DT1` PRNG determinism verifier, `i_ctrltimer` tick loop, `i_intereff` order/placement serializer & replay engine, and D3D11 `Present` for the Co-op HUD overlay (`F9`).
- **`gtmf_coop_bridge.exe`**: persistent TCP Host/Client session broker that keeps the LAN/WAN connection alive seamlessly across `opgame` <-> `tacgame` process transitions and syncs `tacgame_image.cfgpack` for both Quick Battles and Campaign battles.

## Quick Start (1 PC / 2 Instances or 2 PCs over LAN/WAN)
1. Run `build.bat` to compile `gtmf_coop_bridge.exe` and install `dinput8.dll` into the game folder.
2. Start the bridge on Host: `gtmf_coop_bridge.exe --host --port 27055 --slot 0`
3. Start the bridge on Client: `gtmf_coop_bridge.exe --join <HOST_IP> --port 27055 --slot 1` (use `127.0.0.1` for 1-PC testing).
4. Launch the game (zero vanilla files are modified; run `uninstall.bat` to remove `dinput8.dll`).
