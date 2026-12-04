/* SPDX-License-Identifier: MIT */
#ifndef GAME_CORE_H
#define GAME_CORE_H

/*
 * game_core.h — Interface of the pure raycaster logic (game_core.c).
 *
 * Nothing declared here depends on LVGL, the DBI driver, touch/ADKEY or
 * any JieLi SDK-specific call -- by design, so that game_core.c can be
 * compiled both in the badge firmware (clang -target pi32v2) and natively
 * on a PC for the SDL2 simulator (see sim/, a symlink to this same file
 * inside the submodule).
 *
 * game_screen.c (badge) remains the owner of: the band buffer
 * (g_band_buf), the frame timer, the LVGL widgets, the gun sprite
 * (render_gun_on_band()/fill_rect_band() -- static HUD, it stays there),
 * and everything that writes to GRAM or reads touch/buttons.
 *
 * Tick API (game_frame_cb() in game_screen.c orchestrates it, once per
 * FRAME for advance()/consume_fired(), once per BAND for
 * render_band() -- game_core.c has no concept of a "band", that is
 * 100% a decision of game_screen.c):
 *   game_core_advance(now_ms, fire_req)   -- advances the game state
 *   game_core_consume_fired()             -- was a shot fired since the
 *                                             last advance()? (pull,
 *                                             no callback -- game_core
 *                                             never calls game_screen.c)
 *   game_core_render_band(y0, h, buf)     -- paints walls+targets of that
 *                                             strip into buf (RGB565)
 *   game_core_gun_is_kicked(now_ms)       -- is the visual shot kick
 *                                             still active? (query,
 *                                             so that render_gun_on_band()
 *                                             in game_screen.c knows how
 *                                             far to shift the sprite)
 */

#include <stdbool.h>
#include <stdint.h>

/* ==================== Configuration ==================== */

#define SCREEN_W        180
#define SCREEN_H        180
/* BAND_H=120 (3 bands) reserved a static g_band_buf of 86 400 bytes and
 * overflowed the link by ~28.4KB (region `ram0`, see sdk.ld: RAM0_SIZE
 * ~218.4KB, already almost full from the rest of the badge-menu; the link
 * also requires >=32KB free for the malloc heap, ASSERT in sdk.ld). BAND_H=20
 * (18 bands, same single reused buffer, same final 360x360 resolution)
 * lowers the buffer to 14 400 bytes and leaves ~7KB of margin over that heap
 * minimum. This does NOT multiply the CPU cost per band: compute_columns()
 * resolves the raycast + fisheye only once per frame (independent of BAND_H)
 * and game_core_render_band() only reads that cache. */
#define BAND_H          10
#define NUM_BANDS       (SCREEN_H / BAND_H) /* 18 */
#define FOV_DEG         70
#define MAP_SIZE        16
#define MAX_DDA_STEPS   64

/* Wall-height / distance ratio, ported from the reference prototype
 * (SCREEN_H=240, WALL_HEIGHT_SCALE=280 -> ratio 280/240 =
 * 7/6) and scaled to this 360px screen -> 420. */
#define WALL_HEIGHT_SCALE (SCREEN_H * 7 / 6) /* 420 */

#define TARGET_COUNT        6
#define TARGET_HIT_DEG_Q8   ((int32_t)(3.2f * 256.0f)) /* hit-test window, fixed-point Q8 */

/* Fixed-point Q16.16 for all the trig/distances. Avoids an FPU if the
 * pi32v2 does not have a dedicated one; works the same with a native FPU in
 * the PC build, it is just less "free" in cycles there. */
typedef int32_t fx_t;
#define FX_SHIFT 16
#define FX_ONE   (1 << FX_SHIFT)
#define FX_MUL(a, b)  ((fx_t)(((int64_t)(a) * (b)) >> FX_SHIFT))
#define FX_DIV(a, b)  ((fx_t)(((int64_t)(a) << FX_SHIFT) / (b)))
#define FX_FROM_INT(i) ((fx_t)((i) << FX_SHIFT))
#define FX_TO_INT(f)   ((int)((f) >> FX_SHIFT))
#define FX_FROM_FLOAT(f) ((fx_t)((f) * FX_ONE))

/* ==================== Gun: geometry (static HUD) ====================
 * Pure layout constants -- the rendering itself (fill_rect_band(),
 * render_gun_on_band()) stays in game_screen.c, but the geometry does not
 * depend on hardware and game_screen.c needs it to compute which
 * bands the sprite touches (GUN_BAND_FIRST/LAST). GUN_FIRE_MS (kick
 * duration) and the state armed by game_core_try_fire() live in game_core.c
 * -- they are gameplay timing, not geometry; they are queried with
 * game_core_gun_is_kicked(). GUN_KICK_Y (the offset in pixels)
 * stays in game_screen.c: it is pure presentation, only used by
 * render_gun_on_band() there. */
#define GUN_BASE_X        (SCREEN_W / 2)   /* half the screen width, resolution-agnostic */

#define GUN_BODY_COLOR    0x6013   /* #660099 */
#define GUN_LIGHT_COLOR   0x8937   /* #660099 +15% (shadeColor) */
#define GUN_DARK_COLOR    0x200B   /* #660099 -25% (shadeColor) */
#define GUN_SIGHT_COLOR   0x0006   /* #660099 -40% (shadeColor) */

/* Gun geometry expressed as a fraction of SCREEN_W/SCREEN_H (reference
 * basis: the original absolute offsets, measured in pixels at
 * 360x360). Integer division consistent with the rest of the file
 * (WALL_HEIGHT_SCALE, NUM_BANDS) -- no floats. Keeps the HUD's visual
 * proportion constant for any value of SCREEN_W/SCREEN_H. */
#define GUN_BARREL_HALFW  (SCREEN_W * 12 / 360)
#define GUN_BARREL_X0     (GUN_BASE_X - GUN_BARREL_HALFW)
#define GUN_BARREL_X1     (GUN_BASE_X + GUN_BARREL_HALFW)
#define GUN_BARREL_Y0     (SCREEN_H - (SCREEN_H * 105 / 360))
#define GUN_BARREL_Y1     (GUN_BARREL_Y0 + (SCREEN_H * 68 / 360))

#define GUN_SIGHT_HALFW   (SCREEN_W * 3 / 360)
#define GUN_SIGHT_X0      (GUN_BASE_X - GUN_SIGHT_HALFW)
#define GUN_SIGHT_X1      (GUN_BASE_X + GUN_SIGHT_HALFW)
#define GUN_SIGHT_Y0      (SCREEN_H - (SCREEN_H * 111 / 360))
#define GUN_SIGHT_Y1      (GUN_SIGHT_Y0 + (SCREEN_H * 9 / 360))

#define GUN_BODY_HALFW    (SCREEN_W * 21 / 360)
#define GUN_BODY_X0       (GUN_BASE_X - GUN_BODY_HALFW)
#define GUN_BODY_X1       (GUN_BASE_X + GUN_BODY_HALFW)
#define GUN_BODY_Y0       (SCREEN_H - (SCREEN_H * 45 / 360))
#define GUN_BODY_Y1       (GUN_BODY_Y0 + (SCREEN_H * 27 / 360))

#define GUN_GRIP_Y0       (SCREEN_H - (SCREEN_H * 21 / 360))
#define GUN_GRIP_Y1_FULL  (SCREEN_H + (SCREEN_H * 39 / 360))
#define GUN_GRIP_HALFW0   (SCREEN_W * 15 / 360)
#define GUN_GRIP_HALFW1   (SCREEN_W * 9 / 360)

/* One band before the sight (11, not 12) -- the muzzle flash (circles in
 * render_gun_on_band(), see game_core_gun_is_kicked()) is drawn a bit
 * above GUN_SIGHT_Y0 and its upper edge falls in this band; without
 * this margin, gun_force_refresh() (the immediate repaint on firing)
 * would not reach it, and the edge would take up to a full frame to
 * show up the first time. Cost: one extra band per shot in the burst
 * of the immediate refresh -- same reused buffer (g_band_buf), no
 * additional RAM, only ~17% more one-off transfer to GRAM. */
#define GUN_BAND_FIRST  ((GUN_SIGHT_Y0 / BAND_H) - 1)   /* 11 */
#define GUN_BAND_LAST   (NUM_BANDS - 1)                 /* 17 */

/* ==================== Game state ==================== */

typedef struct {
    fx_t    world_x_fx;  /* fixed position on the map, Q16.16 (same unit as g_player_x_fx/y_fx) */
    fx_t    world_y_fx;
    uint8_t active;
} target_t;

extern target_t g_targets[TARGET_COUNT];
extern uint8_t  g_yaw_q8;        /* current camera angle, 0-255 = 0-360° */
extern uint16_t g_shots;

/* Player position on the map, Q16.16 (same unit as g_targets[].world_x_fx/
 * y_fx: 1.0 = one g_map cell). Replaces the fixed spawn point (CAMERA_X_FX/
 * CAMERA_Y_FX in game_core.c, which are now only used as the initial value). */
extern fx_t g_player_x_fx;
extern fx_t g_player_y_fx;

/* ==================== Resolved columns (raycast + fisheye) ====================
 * Already-resolved column result, independent of the band: with the camera
 * fixed in yaw during the whole frame, the per-column result is
 * the same for all bands. compute_columns() (private, called
 * from game_core_advance()) fills it once per frame;
 * game_core_render_band() only reads it. */
typedef struct {
    int draw_start_full;
    int draw_end_full;
    uint16_t color;
    /* RAW Euclidean distance (without anti-fisheye correction) of this
     * column's ray to the wall -- it is not the same `corrected` that is used
     * for wall_h/draw_start/draw_end (that one is the projection perpendicular
     * to the camera). To decide whether a target is hidden by a wall
     * (see compute_target_draw()) the real distance along that line of
     * sight is needed, which is this one. */
    fx_t wall_dist_fx;
} col_cache_t;

/* Requested with zalloc()/released with free() in game_screen.c (game_screen_open()/
 * game_force_exit()) -- that memory lifecycle stays on the hardware side for
 * now, game_core.c only fills it via compute_columns(). */
extern col_cache_t *g_col_cache;

/* Writes a raw RGB565 pixel into an explicit band buffer. It lives here
 * (not in game_screen.c) because both sides need it: game_core.c
 * (game_core_render_band()) and game_screen.c (render_gun_on_band()/
 * fill_rect_band(), which stay there). static inline in a header is the
 * standard C pattern for this -- each .c that includes it gets its
 * own copy, with no linkage conflict. */
static inline void band_px(uint16_t *buf, int y_local, int col, uint16_t rgb565) {
    buf[y_local * SCREEN_W + col] = rgb565;
}

/* ==================== Tick API ====================
 * State reset when opening the screen (game_screen_open() calls it). */
void targets_init(void);

/* Advances the game state ONCE PER FRAME (not per band): movement
 * (if move_forward, with simple point-without-radius collision against g_map --
 * no sliding, if the destination cell is a wall there is no movement that
 * frame at all), respawns, debounce + shot resolution if fire_req, and
 * compute_columns() (raycast+fisheye, once per frame, it already reads the
 * updated position of g_player_x_fx/g_player_y_fx). game_core.c has no
 * concept of a "band" -- deciding WHEN it is time for a new
 * frame (today: "when g_game_band == 0") is the exclusive responsibility
 * of game_screen.c. now_ms comes from the caller -- game_core.c
 * never calls timer_get_ms() directly. */
void game_core_advance(uint32_t now_ms, bool fire_req, bool move_forward);

/* true if a shot was resolved since the last advance() that did so
 * (hit or miss) -- it is reset when queried (pull, only once).
 * game_screen.c queries it after each advance() to decide whether to
 * update the score label and trigger gun_force_refresh(); game_core.c
 * never calls hardware directly. */
bool game_core_consume_fired(void);

/* Paints walls (from g_col_cache) + target overlay of the strip
 * [y0, y0+h) into buf (RGB565, stride SCREEN_W). No side effects,
 * it can be called any number of times per frame with any
 * (y0, h) -- the SDL2 simulator can request a single "band" the height of
 * the whole screen. */
void game_core_render_band(int y0, int h, uint16_t *buf);

/* true if the visual shot kick (GUN_FIRE_MS, defined in
 * game_core.c) is still active at now_ms. render_gun_on_band() (in
 * game_screen.c) queries it to know how far to shift the gun
 * sprite (GUN_KICK_Y, which stays there -- it is presentation, not gameplay). */
bool game_core_gun_is_kicked(uint32_t now_ms);

/* How many targets are still active (no respawn: a deactivated target
 * stays deactivated forever) -- game_screen.c/platform_sdl.c use it
 * together with the TARGET_COUNT macro (already public) for the "targets
 * found/total" label, without needing a separate _total() function. */
int game_core_targets_remaining(void);

/* true when no target is active anymore -- victory condition.
 * For now game_screen.c only changes the label text when querying it
 * (see the note in game_core_targets_remaining()); a dedicated victory
 * screen, if needed, is a later step. */
bool game_core_is_complete(void);

#endif
