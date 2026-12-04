# Memory budget

Numbers come from reading the SDK's linker script and map file (`sdk.ld`, `sdk.map`) for the AC707N, plus build reports. They are specific to the Electronic Cats badge firmware this game is built into.

## RAM (about 218.7 KB SRAM)

| Block | Size |
|---|---|
| LVGL memory pool | 44.0 KB |
| LVGL display buffer | 22.5 KB |
| Lock-screen wallpaper buffer (144x144 RGB565) | 40.5 KB |
| BLE / RCSP static data | about 12.9 KB |
| Badge menu (scanner, GATT, and so on) | about 5-6 KB |
| Fixed system (MMU, exceptions, RTOS, power) | about 5.4 KB, plus about 4 KB scattered |
| General heap | 56.4 KB |
| Game while open | about 80 bytes static, about 18 KB dynamic |

- The linker enforces a 32 KB minimum heap. A static estimate puts the margin above that floor at about 26 KB.
- The game's dynamic memory is the 14,400 byte band buffer plus a per-column cache. Both are allocated when the game opens and freed when it closes, so the rest of the firmware keeps its heap.
- Not measured: free heap at runtime with BLE and LVGL active during play.

## Flash (4 MB NOR, 995,616 byte OTA slot)

| Point in time | `app.bin` | Free in the slot |
|---|---|---|
| Start of the work | 994,688 B | 928 B |
| After the wallpaper change | not recorded | 32,544 B |
| After 180x180 plus 2x upscale | 963,136 B | about 32,480 B |
| Latest build | 963,232 B | 32,384 B |

## What was freed, and how

- **Lock-screen wallpaper:** the stock 144x144 RGB565 image takes 41,472 bytes. Replacing it with a 96x96 image in LVGL's indexed 8-bit format (a 256 color palette plus one byte per pixel) takes 10,240 bytes and frees 31,232 bytes of flash. LVGL already supported that format in this build, so nothing changed where the image is used. `assets/make_lock_wallpaper.py` generates it.
- **Game code cost:** the game's tables are about 1.3 KB and its code is under 5 KB. The 2x upscale compiles to about 112 bytes.

## Ideas not done

- Free the LVGL pool and stop BLE while playing. The game is a separate screen and BLE can be off during play, which could give about 176 KB in theory. Static BLE data is not freed by powering the radio down. Nothing here was built.
- Trim leftover audio/codec code and the Montserrat font data in the stock firmware, and compute the 1 KB sine table instead of storing it. All of that belongs to the upstream firmware.