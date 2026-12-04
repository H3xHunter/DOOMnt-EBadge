#!/usr/bin/env python3
# Derived from tools/make_lock_wallpaper.py in Electronic Cats' jieli-ble-badge-research
# (MIT License, Copyright (c) 2026 Electronic Cats; full text in NOTICE).
# Modified to add "--format indexed8" (and "--size WxH").
"""Generate the firmware-EMBEDDED lock-screen wallpaper C header from an image.

This is the compile-time counterpart to make_lockimg.py:
  - make_lockimg.py       -> a .bin blob you push to flash slot 0x300000 over BLE
                             (changes the wallpaper WITHOUT reflashing the firmware).
  - make_lock_wallpaper.py -> a C header (lock_wallpaper.h) compiled INTO the firmware
                             as the built-in default wallpaper (shown when the BLE slot
                             is empty/invalid). Changing it needs a rebuild + firmware OTA.

Two output formats, both wrapped in an `lv_img_dsc_t lock_wallpaper` displayed via
`lv_img_set_src(img, &lock_wallpaper)` (a VARIABLE source, so it bypasses lv_fs):

  --format rgb565 (default): raw RGB565, little-endian (LV_COLOR_DEPTH=16 native),
      LV_IMG_CF_TRUE_COLOR. 2 bytes/pixel, no quality loss, no decode-time cost.
  --format indexed8: LV_IMG_CF_INDEXED_8BIT -- a 256-entry RGBA8888 palette (fixed
      1024 bytes, always all 256 slots even if fewer colors are used) followed by
      1 byte/pixel of palette indices. Quantized with Pillow's median-cut quantizer +
      Floyd-Steinberg dithering. Much smaller in flash for images with smooth
      gradients/many-but-similar colors, at the cost of a small transient RAM
      allocation during LVGL's image decode (~768 bytes, freed right after) and a
      real (if usually minor) quantization quality loss -- check visually before
      shipping.

Usage:
    make_lock_wallpaper.py <source-image> <out lock_wallpaper.h> [--format rgb565|indexed8] [--size WxH]

Then rebuild the firmware and OTA it (see the custom->custom OTA tutorial).
Requires Pillow:  pip install pillow
"""
import argparse
from pathlib import Path
from PIL import Image

DEFAULT_W = DEFAULT_H = 144   # historical default; BLE-slot buffer (g_lock_img_buf) stays capped
                               # at 144x144 regardless of this embedded default's size (see
                               # lock_img_resolve()/LOCK_IMG_MAX_W/H in lvgl_main.c -- separate feature).


def gen_rgb565(im, w, h):
    data = bytearray()
    for y in range(h):
        for x in range(w):
            r, g, b = im.getpixel((x, y))
            v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            data.append(v & 0xFF)   # RGB565 little-endian
            data.append(v >> 8)
    assert len(data) == w * h * 2

    L = []
    L.append(f"/* {{W}}x{{H}} RGB565 (LV_IMG_CF_TRUE_COLOR), {len(data)} bytes. */")
    L.append(f"static const uint8_t lock_wallpaper_map[{len(data)}] = {{")
    for i in range(0, len(data), 16):
        L.append("    " + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    L.append("};")
    L.append("")
    L.append("static const lv_img_dsc_t lock_wallpaper = {")
    L.append("    .header.always_zero = 0,")
    L.append(f"    .header.w = {w},")
    L.append(f"    .header.h = {h},")
    L.append("    .header.cf = LV_IMG_CF_TRUE_COLOR,")
    L.append(f"    .data_size = {len(data)},")
    L.append("    .data = lock_wallpaper_map,")
    L.append("};")
    return L, len(data)


def gen_indexed8(im, w, h):
    # Median-cut quantize to <=256 colors with dithering (smooth gradients need the
    # dither to avoid banding -- verified on the actual source image before picking this).
    q = im.quantize(colors=256, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG)
    palette_rgb = q.getpalette()   # flat [r,g,b, r,g,b, ...], always padded to 256*3 by Pillow
    used = q.getcolors(65536) or []
    n_used = len(used)

    data = bytearray()
    # Palette: LVGL expects exactly 256 entries of RGBA8888 (lv_color32_t), fixed size
    # regardless of how many are actually used (confirmed in lv_img_buf.c/lv_img_decoder.c:
    # "buf_u8 += sizeof(lv_color32_t) * 256; /*Skip the palette*/"). Unused trailing entries
    # are zero (never referenced by any pixel index).
    for i in range(256):
        r, g, b = palette_rgb[i * 3], palette_rgb[i * 3 + 1], palette_rgb[i * 3 + 2]
        data += bytes((r, g, b, 0xFF))
    # Pixel indices: 1 byte/pixel, row-major, no row padding (8bpp is already byte-aligned).
    idx = q.load()
    for y in range(h):
        for x in range(w):
            data.append(idx[x, y])
    assert len(data) == 256 * 4 + w * h

    L = []
    L.append(f"/* {{W}}x{{H}} LV_IMG_CF_INDEXED_8BIT: 256x RGBA8888 palette ({n_used} colors used)")
    L.append(f" * + {w*h} index bytes, {len(data)} bytes total. */")
    L.append(f"static const uint8_t lock_wallpaper_map[{len(data)}] = {{")
    for i in range(0, len(data), 16):
        L.append("    " + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    L.append("};")
    L.append("")
    L.append("static const lv_img_dsc_t lock_wallpaper = {")
    L.append("    .header.always_zero = 0,")
    L.append(f"    .header.w = {w},")
    L.append(f"    .header.h = {h},")
    L.append("    .header.cf = LV_IMG_CF_INDEXED_8BIT,")
    L.append(f"    .data_size = {len(data)},")
    L.append("    .data = lock_wallpaper_map,")
    L.append("};")
    return L, len(data)


def main():
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("src")
    ap.add_argument("out")
    ap.add_argument("--format", choices=["rgb565", "indexed8"], default="rgb565")
    ap.add_argument("--size", default=None, help="WxH, e.g. 96x96 (default: 144x144)")
    if len(__import__("sys").argv) < 3:
        print(__doc__)
        __import__("sys").exit(1)
    args = ap.parse_args()

    if args.size:
        w, h = (int(v) for v in args.size.lower().split("x"))
    else:
        w, h = DEFAULT_W, DEFAULT_H

    name = Path(args.src).name
    im = Image.open(args.src).convert("RGB").resize((w, h), Image.LANCZOS)

    if args.format == "rgb565":
        body, size = gen_rgb565(im, w, h)
        fmt_desc = "RGB565 (LV_IMG_CF_TRUE_COLOR)"
    else:
        body, size = gen_indexed8(im, w, h)
        fmt_desc = "LV_IMG_CF_INDEXED_8BIT"

    L = []
    L.append(f"/* Auto-generated lock-screen wallpaper: {w}x{h} {fmt_desc}.")
    L.append(" * Shown via lv_img_set_src(img,&lock_wallpaper) (VARIABLE source -> avoids lv_fs).")
    L.append(f" * Source: {name}. {size} bytes. Generated by tools/make_lock_wallpaper.py --format {args.format}. */")
    L.append("#ifndef LOCK_WALLPAPER_H")
    L.append("#define LOCK_WALLPAPER_H")
    L.append('#include "lvgl.h"')
    L.append("")
    L.append(f"#define LOCK_WP_W {w}")
    L.append(f"#define LOCK_WP_H {h}")
    L.append("")
    L.extend(line.replace("{W}", str(w)).replace("{H}", str(h)) for line in body)
    L.append("")
    L.append("#endif /* LOCK_WALLPAPER_H */")
    Path(args.out).write_text("\n".join(L) + "\n")
    print(f"wrote {args.out} from {name}: {size} bytes ({w}x{h} {fmt_desc})")


if __name__ == "__main__":
    main()
