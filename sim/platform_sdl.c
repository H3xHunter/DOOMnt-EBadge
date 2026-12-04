/* SPDX-License-Identifier: MIT */
/*
 * platform_sdl.c — Native DOOM'nt simulator for PC (SDL2).
 *
 * Equivalent of game_screen.c but for Linux/Kali instead of the badge:
 * same game_core.c (symlink, unmodified), a 360x360 SDL window instead
 * of GRAM, keyboard/mouse instead of touch/ADKEY. game_core.c knows
 * nothing about any of this -- it is only consumed through its public API (see game_core.h).
 *
 * Controls:
 *   - Left click + horizontal drag -> rotates the camera (yaw),
 *     same computation as game_drag_cb() on the real badge.
 *   - Up arrow or W (held) -> move forward.
 *   - Space bar -> fire.
 *   - ESC or closing the window -> quit.
 *
 * Note on mapping to real hardware: on the badge, "move forward" will live on the
 * physical "back" button (which loses its normal "back to the menu" function
 * while the game is open -- a 15s hold on the fire button
 * remains the only way out). Here in the simulator I use a dedicated
 * key instead of overloading ESC, because ESC is already "quit" and there is no
 * need to imitate that dual role of the physical button -- that 1:1 mapping is a task
 * for game_screen.c in a later iteration, not for this file.
 *
 * Texture format: SDL_PIXELFORMAT_RGB565, same as the buffer already
 * produced by game_core_render_band() -- no color conversion, the buffer
 * is uploaded straight to the texture.
 *
 * Unlike the badge, here there is no RAM restriction forcing
 * band streaming of 20px: a single "band" the height of the whole
 * screen (game_core_render_band(0, SCREEN_H, buf)) is enough to paint
 * the entire frame at once.
 *
 * render_gun_on_band()/fill_rect_band() ported as-is from
 * game_screen.c -- they are pure computation writing to a buffer (just like
 * game_core_render_band()), with nothing of the badge's real hardware, so
 * the simulator needs them to look the same (the gun is HUD, not something
 * game_core.c exposes).
 */

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game_core.h"

/* GUN_KICK_Y: offset in pixels of the sprite while the kick lasts
 * -- it does not come from game_core.h (it is pure presentation, see the note in
 * game_core.h next to game_core_gun_is_kicked()), so each side of the
 * game (game_screen.c on the badge, this file here) defines it the same way. */
#define GUN_KICK_Y   9

#define TARGET_FRAME_MS  16  /* ~60fps */

/* ==================== Gun (static HUD), ported from game_screen.c ==================== */

static void fill_rect_band(uint16_t *buf, int band_y0, int band_h,
                            int rx0, int rx1, int ry0, int ry1, uint16_t color) {
    int y_start = ry0 > band_y0 ? ry0 : band_y0;
    int y_end   = ry1 < band_y0 + band_h ? ry1 : band_y0 + band_h;
    if (y_start >= y_end) return;
    int x_start = rx0 < 0 ? 0 : rx0;
    int x_end   = rx1 > SCREEN_W ? SCREEN_W : rx1;
    if (x_start >= x_end) return;
    for (int y_full = y_start; y_full < y_end; y_full++) {
        int y_local = y_full - band_y0;
        for (int x = x_start; x < x_end; x++) {
            band_px(buf, y_local, x, color);
        }
    }
}

/* Real circle (dx²+dy²<=r²), not the diamond approximation used by the
 * target overlay in game_core.c (that one is private to compute_target_draw(),
 * and anyway the gun drawing is platform presentation,
 * not gameplay -- same criterion as fill_rect_band()/render_gun_on_band()). */
static void fill_circle_band(uint16_t *buf, int band_y0, int band_h,
                              int cx, int cy, int radius, uint16_t color) {
    int y_start = (cy - radius) > band_y0 ? (cy - radius) : band_y0;
    int y_end   = (cy + radius) < band_y0 + band_h ? (cy + radius) : band_y0 + band_h - 1;
    for (int y_full = y_start; y_full <= y_end; y_full++) {
        int dy = y_full - cy;
        int y_local = y_full - band_y0;
        for (int x = cx - radius; x <= cx + radius; x++) {
            if (x < 0 || x >= SCREEN_W) continue;
            int dx = x - cx;
            if (dx * dx + dy * dy <= radius * radius) {
                band_px(buf, y_local, x, color);
            }
        }
    }
}

static void render_gun_on_band(int band_y0, int band_h, uint32_t now_ms, uint16_t *buf) {
    int kick = game_core_gun_is_kicked(now_ms) ? GUN_KICK_Y : 0;

    /* Muzzle flash drawn BEFORE barrel/sight/body on purpose: this way it
     * ends up "underneath" the gun's opaque geometry and only the part
     * that sticks out above the sight shows (muzzle_y = GUN_SIGHT_Y0-4),
     * instead of covering the sight/barrel from above -- the intended effect is that the
     * flash comes out of the barrel, not floating in front of the gun. Large
     * yellow behind, small white on top (covers the center of the yellow).
     * Same drawing order as game_screen.c -- keeping it identical prevents
     * this seam (the only duplicated function, not a symlink) from diverging. */
    if (game_core_gun_is_kicked(now_ms)) {
        int muzzle_x = GUN_BASE_X;
        int muzzle_y = GUN_SIGHT_Y0 - 4 + kick;
        fill_circle_band(buf, band_y0, band_h, muzzle_x, muzzle_y, 12, 0xFFE0); /* yellow */
        fill_circle_band(buf, band_y0, band_h, muzzle_x, muzzle_y, 7, 0xFFFF);  /* white */
    }

    fill_rect_band(buf, band_y0, band_h, GUN_BARREL_X0, GUN_BARREL_X1, GUN_BARREL_Y0 + kick, GUN_BARREL_Y1 + kick, GUN_BODY_COLOR);
    fill_rect_band(buf, band_y0, band_h, GUN_SIGHT_X0, GUN_SIGHT_X1, GUN_SIGHT_Y0 + kick, GUN_SIGHT_Y1 + kick, GUN_SIGHT_COLOR);
    fill_rect_band(buf, band_y0, band_h, GUN_BODY_X0, GUN_BODY_X1, GUN_BODY_Y0 + kick, GUN_BODY_Y1 + kick, GUN_LIGHT_COLOR);

    /* Grip: trapezoid, not a rectangle -- half-width per row, clipped
     * to the real bottom edge of the screen (SCREEN_H). */
    int grip_y0 = GUN_GRIP_Y0 + kick;
    int y_start = grip_y0 > band_y0 ? grip_y0 : band_y0;
    int y_end   = SCREEN_H < band_y0 + band_h ? SCREEN_H : band_y0 + band_h;
    for (int y_full = y_start; y_full < y_end; y_full++) {
        int y_local = y_full - band_y0;
        int halfw = GUN_GRIP_HALFW0 + ((GUN_GRIP_HALFW1 - GUN_GRIP_HALFW0) * (y_full - grip_y0))
                    / (GUN_GRIP_Y1_FULL - GUN_GRIP_Y0);
        int x0 = GUN_BASE_X - halfw;
        int x1 = GUN_BASE_X + halfw;
        if (x0 < 0) x0 = 0;
        if (x1 > SCREEN_W) x1 = SCREEN_W;
        for (int x = x0; x < x1; x++) {
            band_px(buf, y_local, x, GUN_DARK_COLOR);
        }
    }
}

/* ==================== main ==================== */

/* Logical game buffer (SCREEN_W x SCREEN_H, see game_core.h) vs. displayed
 * window: the texture is uploaded at logical resolution and SDL scales it to the
 * window size (DISPLAY_SCALE x) with an explicit SDL_ScaleModeNearest
 * (see SDL_SetTextureScaleMode below) -- this way SCREEN_W/H can be lowered
 * (less raycasting RAM/CPU) without losing window size or introducing blur. */
#define DISPLAY_SCALE 2
#define WINDOW_W (SCREEN_W * DISPLAY_SCALE)
#define WINDOW_H (SCREEN_H * DISPLAY_SCALE)

int main(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow("DOOM'nt sim",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WINDOW_W, WINDOW_H, SDL_WINDOW_SHOWN);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    /* RGB565: same format produced by game_core_render_band() --
     * we upload the buffer directly, with no color conversion. */
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING, SCREEN_W, SCREEN_H);
    if (!tex) {
        fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    /* Explicit nearest-neighbor scaling when going from SCREEN_W/H (logical
     * buffer) to WINDOW_W/H (window) -- SDL's default for this size
     * mismatch may be linear/blur depending on the driver; this pins it down. */
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);

    /* g_col_cache: see the note next to its declaration in game_core.h --
     * "requested with zalloc()/released with free() in game_screen.c" is the
     * badge version; here, the simulator is the "hardware" side that gets
     * that responsibility. compute_columns() (inside
     * game_core_advance()) writes SCREEN_W entries there without checking
     * NULL -- if it is not allocated before the first advance(), segfault. */
    g_col_cache = calloc(SCREEN_W, sizeof(col_cache_t));
    if (!g_col_cache) {
        fprintf(stderr, "calloc(g_col_cache): sin memoria\n");
        SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    targets_init();

    static uint16_t screen_buf[SCREEN_W * SCREEN_H];

    bool running = true;
    bool dragging = false;
    int  drag_last_x = 0;
    /* Fractional-remainder accumulator (Bresenham-style pattern) -- without
     * this, dx*256/(360*3) truncates to 0 for |dx|<5px, and a slow drag (with
     * many small-dx events) does not rotate anything. By accumulating the raw
     * numerator between events and extracting only the divisible integer part
     * each time, no movement is lost no matter how small
     * the dx of an individual event is -- the total rotation stays
     * proportional to the real accumulated displacement. It is reset on each
     * new press (see SDL_MOUSEBUTTONDOWN) so as not to carry over the remainder
     * of a previous drag into a new one. */
    int32_t drag_accum_q8x256 = 0;
    bool fire_req = false;

    while (running) {
        uint32_t frame_start_ms = SDL_GetTicks();

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_QUIT:
                running = false;
                break;
            case SDL_KEYDOWN:
                if (e.key.keysym.sym == SDLK_ESCAPE) {
                    running = false;
                } else if (e.key.keysym.sym == SDLK_SPACE && !e.key.repeat) {
                    fire_req = true;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    dragging = true;
                    drag_last_x = e.button.x;
                    drag_accum_q8x256 = 0;
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    dragging = false;
                }
                break;
            case SDL_MOUSEMOTION:
                /* Same computation as game_drag_cb() in game_screen.c:
                 * ~1 degree (0.7 in q8 units) every 3px of drag, but
                 * with the remainder of the division accumulated between events
                 * (see drag_accum_q8x256 above) instead of discarded. */
                if (dragging) {
                    int dx = e.motion.x - drag_last_x;
                    if (dx != 0) {
                        drag_accum_q8x256 += dx * 256;
                        int16_t delta_q8 = (int16_t)(drag_accum_q8x256 / (360 * 3));
                        drag_accum_q8x256 -= (int32_t)delta_q8 * (360 * 3);
                        g_yaw_q8 = (uint8_t)(g_yaw_q8 + delta_q8);
                        drag_last_x = e.motion.x;
                    }
                }
                break;
            default:
                break;
            }
        }

        /* Move forward: continuous state (held), not a single-shot
         * event like firing -- SDL_GetKeyboardState reflects which
         * keys are pressed RIGHT NOW, not an event queue. */
        const uint8_t *keys = SDL_GetKeyboardState(NULL);
        bool move_forward = keys[SDL_SCANCODE_UP] || keys[SDL_SCANCODE_W];

        uint32_t now_ms = SDL_GetTicks();
        game_core_advance(now_ms, fire_req, move_forward);
        fire_req = false;

        /* Pull, not callback -- same contract as game_frame_cb() on the
         * badge: game_core.c never calls anything in this file directly. */
        bool fired = game_core_consume_fired();
        (void)fired; /* no sound/flash yet -- the visual kick is already
                      * covered by render_gun_on_band() via game_core_gun_is_kicked() */

        game_core_render_band(0, SCREEN_H, screen_buf);
        render_gun_on_band(0, SCREEN_H, now_ms, screen_buf);

        void *pixels;
        int pitch;
        SDL_LockTexture(tex, NULL, &pixels, &pitch);
        for (int y = 0; y < SCREEN_H; y++) {
            memcpy((uint8_t *)pixels + (size_t)y * pitch,
                   screen_buf + (size_t)y * SCREEN_W,
                   SCREEN_W * sizeof(uint16_t));
        }
        SDL_UnlockTexture(tex);

        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        char title[80];
        int total = TARGET_COUNT;
        int found = total - game_core_targets_remaining();
        if (game_core_is_complete()) {
            snprintf(title, sizeof(title), "DOOM'nt sim -- targets %d/%d COMPLETO", found, total);
        } else {
            snprintf(title, sizeof(title), "DOOM'nt sim -- targets %d/%d  %d shots", found, total, g_shots);
        }
        SDL_SetWindowTitle(win, title);

        uint32_t elapsed_ms = SDL_GetTicks() - frame_start_ms;
        if (elapsed_ms < TARGET_FRAME_MS) {
            SDL_Delay(TARGET_FRAME_MS - elapsed_ms);
        }
    }

    free(g_col_cache);
    g_col_cache = NULL;

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
