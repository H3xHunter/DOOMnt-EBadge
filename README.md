# DOOM'nt

A fixed-point raycaster shooting gallery for the JieLi AC707N e-badge, built on top of [Electronic Cats' badge firmware research](https://github.com/ElectronicCats/jieli-ble-badge-research). DOOM-style look, no floats, no framebuffer, about 18 KB of dynamic RAM.

![DOOM'nt running on the badge](assets/demo.gif)

> **This is not a port of real DOOM.** Real DOOM needs a 259 KB framebuffer at native resolution and a multi-megabyte heap. The badge has about 218 KB of SRAM in total. This is a Wolfenstein-style raycaster that borrows the look.

## Status

[Issues log](docs/issues-log.md)

- The game runs and plays well on real hardware as a separate screen launched from the badge menu. Tested on the build from 2026-09-15 (21:35 UTC).
- Known issues:
  - **The badge can still freeze.** It first showed up around the exit path (holding the fire button for 15 s is the only safe exit). Adding `lcd_wait_busy()` before freeing the band buffer did not fully resolve it, and the cause is not known yet.
  - There is no power-off and no recovery port, so a frozen badge usually has to wait until the battery drains. Keep that in mind before you flash.
  - On the PC simulator, holding W can make the process exit after a random time. Root cause unknown, not yet checked on hardware.
  - Single- vs multi-touch on the AXS5106L touch controller was never tested; the game assumes single touch.
- **Flashing a badge can brick it.** There is no UART and no USB recovery; firmware only updates over BLE. Read the Electronic Cats flashing docs first and flash at your own risk.

## What it does

- Raycaster with a DOOM-style palette, Q16.16 fixed point, delta-time movement.
- 6 targets at fixed positions in the map, distance-scaled and hidden behind walls.
- Muzzle flash and a gun HUD drawn per band.
- Controls on the badge: touch drag rotates the camera, button 1 moves forward, button 2 fires (hold 15 s to exit).

## Hardware

| Part | Detail |
|---|---|
| Board | E87 / DragonJAR badge, two ADKEY buttons. The only board this game supports (see below) |
| SoC | JieLi AC707N (BR35 family, pi32v2), no FPU |
| Display | 360x360 round, RGB565, QSPI, ST77916-class controller with its own GRAM |
| Touch | AXS5106L capacitive |
| Memory | about 218.7 KB SRAM, 4 MB NOR flash |
| Constraint | linker enforces a 32 KB minimum heap; the OTA slot is 995,616 bytes |

## How it fits in memory

[Memory budget](docs/memory-budget.md)

A full 360x360 RGB565 framebuffer is 259 KB, more than the whole SRAM. The trick is that the display controller keeps its own GRAM, so the game renders in horizontal bands into a 14,400 byte buffer and streams each band to the panel. The game renders at 180x180 and upscales 2x with nearest neighbor while sending each band.

Game buffers are allocated only while the game is open, so the rest of the firmware keeps its heap. Details and the RAM map are in `docs/memory-budget.md`.

## Try it on PC

Requires `gcc` and the SDL2 dev package.

```sh
sudo apt install libsdl2-dev
cd sim
make
./doomnt_sim
```

Mouse drag rotates, W or Up moves forward, Space fires, Esc quits. `core/game_core.c` is the same logic that runs on the badge.

## Put it on the badge

[Flashing](docs/flashing.md) · [Integration](firmware/integration.md)

You need the Electronic Cats `jieli-ble-badge-research` repo and its build setup. This repo does not include the JieLi SDK, firmware images or toolchain.

**Supported board: the two-button E87 only** (`--board e87`, Electronic Cats' default). Do not build this for the DG01 wristband (`--board dg01`). It has a single button, so the game could not fire, move or exit, and its button handler runs before the game's button code.

1. Follow the Electronic Cats build docs until you can build their stock E87 firmware.
2. Run `firmware/install-into-sdk.sh <sdk-root>/SDK/apps/common/ui/lvgl_v8` to copy the game files into the SDK tree. Pass that `lvgl_v8` directory, not the SDK root. The sources must live inside the SDK tree because the SDK link step only collects objects it builds itself.
3. Apply the small edits in `firmware/integration.md` (menu entry, button mapping, source list, wallpaper).
4. Regenerate the Electronic Cats patch (their build guide, "Modifying the firmware"), then build with `./scripts/build-badge-fw.sh --board e87 --ota`.
5. Flash with their `qix` tool. See `docs/flashing.md`.

Last checked on 2026-12-04 against Electronic Cats `main` at `1802a88` and the vanilla SDK commit `d016768`: the install script, every edit in `integration.md` and a full E87 build all worked (`app.bin` 962,976 bytes, 32,640 bytes spare in the OTA slot). A newer upstream may move the lines those edits anchor on.

## Problems found along the way

The full log, with symptom, root cause and fix for each, is in `docs/issues-log.md`. Highlights:

- **Static buffers starved the heap**, which broke the scanner and the update screen. Fix: allocate game buffers per session.
- **Direct GRAM writes desynced LVGL**, hanging the badge after leaving the game. Fix: resync the draw area and invalidate on exit.
- **A 180x180 logical size updated only a quarter of the panel.** Fix: keep physical coordinates and upscale each band in software.
- **Choppy camera rotation** came from integer truncation of small drags. Fix: a fractional remainder accumulator.
- **Movement was too slow on hardware** because it was per frame, not per time. Fix: delta-time movement.
- **Putting the game source outside the SDK failed at link time** because of how the SDK collects object files.

## Credits and licenses

- Firmware base, build scripts, patch mechanism, OTA server and the `qix` flashing tool: [Electronic Cats `jieli-ble-badge-research`](https://github.com/ElectronicCats/jieli-ble-badge-research).
- SDK: JieLi. Not redistributed here.
- Lock-screen wallpaper generator: extended from the Electronic Cats tool (MIT).
- Game code and simulator: MIT, see LICENSE.

Not affiliated with Electronic Cats or JieLi.