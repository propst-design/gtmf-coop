# Pitfalls: why GTMF co-op battles desync

Notes for modders, from building this mod. Addresses are offsets inside the named module for GRAVITECH3 6.02 x64 and will move with game updates.

## The basic problem

The two PCs do not send each other the battle. They send orders, and each PC simulates the whole battle itself, 20 turns a second. That only works if both get exactly the same result every turn. One soldier using one extra random number is enough: his next choice changes, then his squad's, then everyone's.

The game was built for one player, so it often lets **your screen** affect **the battle**. Most of the bugs below are that same mistake in different places.

## What your camera can change

| Trap | What happened | What fixed it |
|---|---|---|
| **Effects that use the battle's random numbers** | Wheel dust (`adv_physic+0x152360`) and close-up soldier sway (`adv_physic+0xB95B0`) only run near the camera, but draw from the vehicle's or soldier's own random numbers. | Give those effects separate random numbers. |
| **Dust and smoke that block sight** | Puffs live in the renderer, but sight checks stop at them. Different puffs meant a soldier saw a target on one PC only. | Seed the blocking puffs from the battle, and ignore the camera limit for them. |
| **Soldier poses** | Soldiers far away or off screen get simpler poses. Sight starts at the head and aim at the weapon. | Give every soldier the full pose. |
| **Boarding and leaving vehicles** | Past 1,000 m from the camera the game skips the animation and moves the soldier at once. | Use the same path on both PCs. |
| **Broken tracks** | The distance a track has rolled is only wrapped back to a small number when the track is drawn. When a track breaks, the physics uses that number, now rounded differently. | Wrap it after every physics step. |
| **Aircraft avoiding each other** | Which of two aircraft gives way was decided by comparing memory addresses. | Fixed by the game itself since the Dec 27 2026 build, in its deterministic mode. |
| **Burning vehicles** | The spot where a wreck lights the ground depended on which of its smoke was in view (`adv_physic+0x174B40`). | Choose the spot without asking the camera. |

## What your PC can change

- **CPU maths.** `rsqrtss`, `rsqrtps` and `rcpps` give approximate answers that differ between AMD and Intel. The battle modules use 626 of them. This mod replaces them with exact maths in memory.
- **Memory addresses.** Five places in `adv_physic` use an object's address as if it were random. Addresses differ on every launch, so use creation IDs instead.
- **Order of nearby objects.** Lists of neighbours come out in an order that depends on each PC's history, and soldiers bumping into each other are handled in that order. Sort them by something both PCs share.
- **Threads and clocks.** Background threads, time limits and `GetTickCount` give different results on different PCs. In co-op, battle code runs on one thread and reads a clock that moves with the turns.
- **"Personal" options.** Some settings that look cosmetic change the battle. Horizon range (`ext_horizont`) also limits how far units can spot, and `show_enemy` changes which random numbers soldiers use.
- **Saved layouts.** If `tacplc_image.cfgpack` is left over from an earlier battle, the game restores it instead of placing squads itself.

## What your controls can change

- **An order is more than its message.** One order route also marks each soldier as "ordered by the player" (`adv_interf+0x13FA0` calls the unit's `+0x5A0` function) before it sends the order. Copying the order without the mark split a battle later on.
- **Menus and clicks run on one PC only,** and can use up battle random numbers. Undo whatever they used.
- **Deployment counts too.** Copying final squad positions is not enough, because soldiers keep hidden state from how they got there. Run every move on both PCs, on the same turn.

## Mistakes we made

- **Giving an effect its own random numbers without checking what it writes.** Our first dust fix did this. The same function also set how much sight-blocking dust a vehicle raised, so the fix caused a new desync.
- **Freezing the battle clock everywhere.** At the end of a battle, the game waits on a clock for a thread to stop. Ours had stopped moving, so the game froze.
- **Hiding a flag without finding everything that reads it.** We thought `intereff+0x1009` meant "digging trenches". It means "in deployment", and hiding it broke squad placement.
- **Testing two copies that were too alike.** Sharing one folder, CPU, camera view and leftover layout hid several of these bugs.

## How to find the next one

1. **Compare every turn, not just the end.** This mod compares squads, vehicles, soldiers and random numbers each turn, and names the first difference in `desync_report_slot0.txt` or `desync_report_slot1.txt`.
2. **Do not trust the turn it reports as the cause.** It is where the damage surfaced. One wrong fire showed up 658 turns later, about 33 seconds.
3. **Force the difference.** Point the two cameras apart, change one copy's settings, or make one copy round differently. Do not wait for luck.
4. **Compare the hidden state directly.** A rare bug can stay in sync for many battles, so a clean run proves little. Checking that a value now matches on both PCs proves more.
5. **Put the bug back.** If undoing the fix does not bring the desync back, you may have fixed something else.

## Not solved or not proven

- One two-PC battle split on the turn it was unpaused. The order mark above is the likely cause, but this was never proven.
- Windows' own maths functions matched on the one AMD and Intel pair tested. Other Windows versions could differ.
- Static disassembly audit of `adv_game.codelib` (2026-12-25): all `vt[0xD0]`/`vt[0xD8]`/`vt[0x80]` and float-threshold sites were inspected. Only `i_pileff` (`0x0FC263`) calls `i_camera->vt[0xD0]` for render-only caterpillar track-link draw culling (`< [rbx+0x154]`); `SquadVoiceTick` (`0x06F820`) is already isolated by `Detour_SquadVoiceTick`. No unpatched `i_camera` gameplay/RNG gates were found in `adv_game.codelib`.
- Heavy losses, aircraft and long battles between two PCs have had little testing.
