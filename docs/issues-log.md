# Issues log

Every problem hit while building DOOM'nt, with symptom, root cause, fix and why it worked. Open problems are at the end.

## Memory

**Full DOOM does not fit in RAM**
- Symptom: a 360x360 RGB565 framebuffer is 259 KB, more than the whole SRAM (about 218.7 KB).
- Fix: render in horizontal bands into a small buffer and stream each band to the display controller's own GRAM with `lcd_set_draw_area` + `lcd_draw_kistart` / `lcd_draw_continue`.
- Why it works: the panel controller keeps its own GRAM. A demo that uploads a 253 KB image through a 14.4 KB recycled buffer proved it. The band buffer is 14,400 bytes.

**Link error, `ram0` over by 28,448 bytes**
- Root cause: a static 86,400 byte band buffer (a 120 row band).
- Fix: a 20 row band at first, then dynamic `zalloc()` / `free()` while the game is open.

**Scanner saw nothing and the Update screen froze the badge**
- Root cause: static game buffers starved the heap.
- Fix: allocate game buffers per game session, and raise the heap size in the linker config. The linker also enforces a 32 KB minimum heap (`ASSERT(MALLOC_SIZE >= 0x8000)`).

**Going to 180x180 must not regress RAM**
- Risk: a smaller logical size would shrink the band buffer and look like a saving that is not real.
- Fix: `BAND_H` went from 20 to 10, so the buffer stays 14,400 bytes, identical to the 360 design.

**Wallpaper RAM buffer did not shrink**
- The 40.5 KB lock-screen buffer belongs to the BLE-updatable wallpaper feature, not to the embedded image. Shrinking the image saved flash, not RAM.

## Display

**Two panel drivers, easy to mix up**
- The Electronic Cats firmware carries two panel drivers: `lcd_qspi_st77916_320x385.c` (retargeted to 360x360) for the E87, and `lcd_qspi_badge2_360x360.c` for the DG01 wristband, whose panel is a JD9855 (lc9855-class).
- Early in this work the JD9855 was wrongly taken to be this badge's controller, because the second driver's comment names it. This badge is an E87, and its build enables the ST77916 driver (`TCFG_LCD_SPI_ST77916_ENABLE 1`, the other off). The game's band streaming to GRAM is confirmed working on this panel.

**180x180 logical size updated only a quarter of the panel**
- Root cause: `lcd_set_draw_area()` calls used `SCREEN_W-1` / `SCREEN_H-1`, which became 179 on a 360 panel.
- Fix: restore physical coordinates 0..359 and upscale each band 2x with nearest neighbor in software before sending it.
- Why: the SoC's scaler (`jlgpu`) is not connected to this display path, and duplicating pixels is cheap next to raycasting. Confirmed on hardware.

**Gun HUD scaled wrong**
- Root cause: absolute pixel offsets.
- Fix: express the geometry as fractions of the screen size, with integer math.

**Wrong wall heights and wrong colors**
- Wall height reused the field-of-view constant, fixed with its own `WALL_HEIGHT_SCALE`. Colors were fixed after misuse of the LVGL canvas color helpers.

**Only one band visible, a scanning-line effect**
- Root cause: an `lv_canvas` was repositioned per band.
- Fix: write bands straight to the controller instead of through LVGL.

**RGB565 is the floor**
- The SoC output supports only RGB565 and RGB888, so reducing color depth is not an option.

## Input

**Camera rotation felt choppy**
- Symptom: slow drags did nothing and fast drags jumped, the same on badge and simulator.
- Root cause: integer division truncated small drag deltas to zero on every event.
- Fix: a fractional remainder accumulator (Bresenham style) that keeps what the division drops.

**Movement was far too slow on the badge**
- Root cause: movement was per frame, and the badge renders at a few fps.
- Fix: delta-time movement at 3 cells per second, with a 100 ms clamp so a scheduler stall cannot push the player through a wall.

**Control mapping is deliberate**
- Fire shoots, and holding it for 15 s is the only exit. The back button is forward only. Touch drag turns the camera. The exit is handled in the button driver so it still fires if the render loop stalls.

## Build

**Game source outside the SDK tree does not link**
- Symptom: it compiled, then failed with `file not found` and `undefined reference`. With link-time optimization, an unused function can also vanish from the binary without any error, which hides the problem.
- Root cause: `#include` paths resolve from the including file's directory, and the SDK builds its linker object list with `find` over its own build directory, so objects built elsewhere are never linked.
- Fix: keep the game sources inside the SDK tree and share them with the simulator.

**Patch drift**
- The build script refuses to run if the committed patch does not match the SDK tree. Regenerate the patch after any SDK-tree change, and exclude three auto-generated binaries that rebuild on every clean build (`fileList.dumy`, `data.bin`, `text.bin`). Including them once added about 25,000 lines.

**Simulator crash on first run**
- Root cause: the platform layer never allocated the column cache that the game core expects the platform to provide.
- Fix: allocate it in `main()`.

## Flashing

- **`connect` failing:** run `qix scan` first, even if it finds nothing. The cause is unknown; initializing the Bluetooth stack is a guess.
- **Unstable BLE:** reset the adapter (see `flashing.md`) and wait for `UP RUNNING`.
- **Custom to custom flash timed out:** the write timeout in the `qix` transport was 5 s; raising it to 15 s fixed it. The cause was the timeout, not pairing. That change is local (`send_raw()` in `tools/qix-ble/qix_ble/transport.py`); Electronic Cats' repo still has 5 s as of `1802a88`.
- **Interference:** a transfer of about 1 MB takes minutes. If it fails midway, retry away from busy 2.4 GHz traffic.
- **Hung badge:** there is no power-off and no recovery port, so you wait for the battery to drain.

## Dead ends

- **Port real DOOM:** needs a 259 KB framebuffer and a multi-megabyte heap. Rejected.
- **Emulate the chip:** no QEMU support for pi32v2. A Ghidra processor module exists for static disassembly only. The game is simulated at application level instead.
- **Hardware scaling:** the scaler module exists but is not wired to this display path.
- **Lower color depth:** not supported by the hardware.

## Open problems

- **The badge can still freeze.** It first appeared around the 15 s exit. A resync of the draw area and LVGL on exit (`_lv_inv_area`) fixed an earlier version of the freeze. A later attempt added `lcd_wait_busy()` before freeing the band buffer, because DMA might still read freed memory, plus an `EXIT:WAIT` label as a diagnostic. It did not fully fix the freeze. The cause is unknown. `lcd_wait_busy`, `lcd_draw_kistart` and `lcd_draw_continue` are closed binaries, so a timeout inside them cannot be ruled in or out.
- **Simulator exits when W is held,** after a random time. It was never reproduced under a debugger, and nothing in the code ties W to quitting. Not checked on hardware.
- **Touch:** single versus multi-touch on the AXS5106L was never tested.
- **Frame rate** on the badge after the 180x180 change was never measured, and neither was the CPU cost of the 2x upscale.