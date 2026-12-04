/* SPDX-License-Identifier: MIT */
/*
 * game_screen.c — Raycaster shooting-gallery mini-game for the E-badge.
 *
 * It follows the same manual screen pattern used by the rest of the badge
 * (see scanner_screen_open / scanner_back_cb in lvgl_main.c, inside
 * patches/badge/badge-menu.patch): a global lv_obj_t*, an _open() function that
 * does lv_scr_load() + kp_set_one() on an invisible 1x1px button, and a
 * _back_cb() that cleans up state and returns to the menu.
 *
 * Render: classic DDA raycaster, fixed camera that only rotates (yaw), by
 * streaming in 18 vertical bands of 360x20px RGB565 into a single
 * 14.4KB buffer (zalloc()'d in game_screen_open(), see the note next to
 * g_band_buf). The bands do NOT go through lv_canvas/lv_obj_invalidate(): they are
 * pushed straight to the panel controller's own GRAM via
 * lcd_set_draw_area()/lcd_draw_kistart()/lcd_draw_continue() (see the note
 * next to game_frame_cb()) -- the controller retains each band already
 * sent while the host prepares the next one, confirmed in this same
 * SDK/board by board_ac707n_demo.c (it uploads the 253KB "gatito" image with
 * the same pattern and a recycled 14,400 byte buffer). An lv_canvas
 * that is repositioned with lv_obj_set_pos() does NOT work for this: LVGL only
 * retains in MCU RAM what the widget has at that moment, so when
 * moving it the rest of the screen stays black -- that was the real bug
 * of the first version of this file. The score label DOES remain
 * a normal LVGL lv_obj, exclusive owner of band 0 (row
 * 0-19) -- the raycaster never writes there, see the note next to
 * game_screen_open(). Total badge RAM: ~218.7KB SRAM, no PSRAM (see the
 * note next to BAND_H).
 *
 * Input: horizontal drag over the whole screen -> yaw (same pattern as
 * mouse_pad_cb in the Mouse tool). Physical button 2 (KEY_AD_NUM1) -> fire
 * (pulse) + if held down for 15s, the ONLY way to exit the game
 * (game_force_exit(), see keypad_read()) -- critical escape hatch, do not
 * touch its logic. Physical button 1 (KEY_AD_NUM0) -> move forward (level, not
 * pulse: g_game_move_req reflects whether it is pressed right now), it is NO LONGER
 * "back to the menu" while the game is open -- unlike the
 * rest of the badge's screens, here keypad_read() does not emit LV_KEY_ENTER
 * for this button if g_game_active, so game_back_cb() (below) becomes
 * unreachable during a match; it still exists in case the game
 * receives keyboard focus before g_game_active is set to 1 (see
 * game_screen_open()), an edge case already tolerated there.
 *
 * g_menu_scr, kp_set_menu() and kp_set_one() are exposed (non-static) from
 * lvgl_main.c via badge_menu_shared.h, included further below.
 *
 * game_core.c/.h: the pure raycaster logic (trig, DDA, target/score
 * state, column resolution) lives separately in game_core.c,
 * with no LVGL/SDK dependencies -- see the architecture note in
 * game_core.h. This file (game_screen.c) remains the owner of everything
 * that touches hardware: the band buffer, the frame timer, the LVGL widgets,
 * touch/buttons, and the GRAM transfer.
 */

#include <stdlib.h>
#include "lv_conf.h"
#include "system/includes.h"
#include "lvgl.h"
#include "key_driver.h"
#include "badge_menu_shared.h"  /* g_menu_scr / kp_set_menu / kp_set_one, no longer static in lvgl_main.c */
#include "game_core.h"          /* pure raycaster logic, see note above */

/* Low-level API of the DBI driver (cpu/br35/ui_driver/, interface/ui/cpu/br35/dbi.h).
 * Declared extern here instead of #include "dbi.h", the same pattern used by
 * apps/watch/board/br35/board_ac707n_demo/board_ac707n_demo.c for the
 * same purpose (uploading the "gatito" image by streaming). */
extern void lcd_set_draw_area(int xstart, int xend, int ystart, int yend);
extern void lcd_draw_kistart(uint8_t *buf, int xstart, int xend, int ystart, int yend);
extern void lcd_draw_continue(uint8_t *buf, int xstart, int xend, int ystart, int yend);
extern void lcd_wait_busy(void);

/* ==================== Configuration (hardware) ====================
 * SCREEN_W/H, BAND_H, NUM_BANDS, FOV_DEG, MAP_SIZE, MAX_DDA_STEPS,
 * WALL_HEIGHT_SCALE, TARGET_COUNT, TARGET_HIT_DEG_Q8 and the GUN_* geometry
 * defines were moved to game_core.h -- they are
 * config that the pure logic also needs (compute_columns(),
 * targets_init(), etc). What remains here is specific to the frame
 * timer / hardware. */

#define BAND_PERIOD_MS   12   /* timer tick per EACH band (1/18 of a frame),
                                * not per full frame -- see the note in
                                * game_frame_cb(). 18 bands * 12ms ~= 216ms
                                * per full frame (~4.6 fps). Conservative
                                * starting value to leave room for the
                                * keyboard/touch polling between bands;
                                * adjust downward once confirmed on
                                * hardware that it does not reintroduce the blocking. */
/* ==================== Game state ====================
 * fx_t/FX_*, target_t/g_targets/g_yaw_q8/g_shots, FIRE_DEBOUNCE_MS,
 * GUN_FIRE_MS and g_gun_fire_until_ms now live in game_core.c/.h (gameplay
 * logic) -- this file queries the kick via game_core_gun_is_kicked()
 * and the progress via game_core_targets_remaining()/game_core_is_complete(). */

/* Communication with keypad_read() (see lv_port_indev.c) */
volatile unsigned char g_game_active = 0;
volatile unsigned char g_game_fire_req = 0;
/* Button 1 = move forward while the game is open (it stopped being "back
 * to the menu" -- see keypad_read(), which no longer emits LV_KEY_ENTER for this
 * button when g_game_active). Unlike g_game_fire_req (a
 * single-shot event, cleared when consumed), this is a level: it reflects
 * whether the button is pressed RIGHT NOW, keypad_read() sets and clears it
 * directly -- game_frame_cb() only reads it, never clears it. */
volatile unsigned char g_game_move_req = 0;

/* ==================== LVGL widgets ==================== */

static lv_obj_t   *g_game_scr;
static lv_obj_t   *g_game_keytgt;   /* invisible 1x1px button, LVGL focus of physical button 1 (see game_back_cb()) */
static lv_obj_t   *g_game_score_lbl;
static lv_timer_t *g_game_frame_timer;

/* Band buffer: 360 x 20 x 2 bytes (RGB565) = 14 400 bytes. Requested with
 * zalloc() in game_screen_open() and released in game_back_cb()/
 * game_force_exit() -- it used to be a permanent static array in .bss, which
 * left only ~6.3KB of margin over the hard 32KB heap minimum
 * required by the link (ASSERT(MALLOC_SIZE >= 0x8000) in sdk.ld), not enough
 * for BLE scan/OTA to operate normally even without the game open.
 * As a pointer: NULL while the game is closed, real memory only
 * during the game session. */
static uint8_t *g_band_buf;

/* g_col_cache: same reason, see above and the note next to col_cache_t. */
/* LV_IMG_BUF_SIZE_TRUE_COLOR (lv_img_buf.h), not LV_CANVAS_BUF_SIZE_TRUE_COLOR: the latter
 * is just an alias of the former but lives behind `#if LV_USE_CANVAS` (lv_canvas.h) --
 * the raycaster no longer uses the lv_canvas widget (see the architecture note at the top of the
 * file), so there is no need to re-enable LV_USE_CANVAS just for this size macro,
 * and the LV_USE_CANVAS=0 that the upstream badge-menu ships with is respected (memory savings). */

/* The physical panel is a FIXED 360x360 (confirmed in the JD9855 driver,
 * lcd_qspi_badge2_360x360.c) -- independent of SCREEN_W/SCREEN_H from
 * game_core.h, which today are 180 (the raycaster's LOGICAL resolution after the
 * resolution change, not the panel's physical one). Everything that talks
 * directly to the panel (lcd_set_draw_area(), lcd_draw_kistart()/
 * lcd_draw_continue(), and the real size of g_band_buf) uses these
 * physical constants, NEVER SCREEN_W/SCREEN_H. */
#define PHYS_W       360
#define PHYS_H       360
#define PHYS_BAND_H  (BAND_H * 2)   /* physical band after the 2x vertical upscale: 20 rows, same as the original BAND_H=20 from when SCREEN_W was 360 */

#define BAND_BUF_SIZE LV_IMG_BUF_SIZE_TRUE_COLOR(PHYS_W, PHYS_BAND_H)   /* 360*20*2 = 14 400 bytes, same as the original size */

/* Band currently in progress within the frame (0..NUM_BANDS-1). See the note
 * next to game_frame_cb(): rendering is spread over one timer tick per
 * band, not all 18 at once. */
static uint8_t g_game_band;

/* band_px() now lives in game_core.h (static inline) -- game_core_render_band()
 * also needs it. fill_rect_band()/render_gun_on_band()
 * (below) keep using it the same way, via the include.
 *
 * GUN_KICK_Y: offset in pixels of the sprite while the kick lasts
 * -- ported from kickY of the prototype (drawGun, frame==="fire" -> shifts
 * the gun 6px down for ~90ms), x1.5 -> 9px. Pure presentation, it
 * stays here (GUN_FIRE_MS, the duration, lives in game_core.c -- see
 * game_core_gun_is_kicked()). */
#define GUN_KICK_Y   9

/* ==================== Gun (static HUD) ====================
 * render_band()/render_targets_on_band() (walls + target overlay)
 * were moved to game_core_render_band() -- they are pure computation writing
 * to a buffer, with nothing hardware-related. What remains here is the gun
 * sprite, which DOES stay in game_screen.c (see game_core.h). */

/* Procedural gun sprite, ported from the reference prototype (canvas
 * 240x240, drawGun() function in badge-raycaster-prototype.jsx) and scaled
 * x1.5 to this 360x360 screen. It is a fixed on-screen HUD overlay
 * (yaw only rotates the world, the gun does not move) -- it is drawn the same way as
 * the targets: by rectangles/trapezoid intersected with the current band,
 * with no raycast or state of its own. Pieces, in the same drawing order as the
 * prototype (later = on top): barrel, sight, muzzle flash (if
 * game_core_gun_is_kicked(), see fill_circle_band()), body/slide,
 * grip.
 *
 * Colors: all derived from the same base tone #660099 with the prototype's
 * shadeColor() function (+15% lighter body/slide, -25%
 * darker grip), instead of introducing loose tones -- including
 * the sight, which in the prototype uses a fixed near-black gray (#1c1c1a) unrelated
 * to bodyColor; here the same purple is darkened -40% instead,
 * so as not to bring in a color foreign to the gun's palette.
 *
 * The GUN_* geometry/color defines live in game_core.h (shared
 * config) -- they are pure constants, with no logic, so they were moved
 * together with the rest of the config (SCREEN_W/H, BAND_H, etc). Barrel:
 * fillRect(-8,-70,16,45) of the prototype x1.5. Sight: fillRect(-2,-74,4,6)
 * x1.5. Body/slide: fillRect(-14,-30,28,18) x1.5. Grip:
 * trapezoid (-10,-14)-(10,-14)-(6,26)-(-6,26) x1.5, half-width interpolated
 * per row, clipped to the real bottom of the screen.
 */

/* Fills [rx0,rx1) x [ry0,ry1) (full-screen coords) with a solid
 * color, clipped to the current band [band_y0, band_y0+BAND_H). */
static void fill_rect_band(int band_y0, int rx0, int rx1, int ry0, int ry1, uint16_t color) {
    int y_start = ry0 > band_y0 ? ry0 : band_y0;
    int y_end   = ry1 < band_y0 + BAND_H ? ry1 : band_y0 + BAND_H;
    if (y_start >= y_end) return;
    int x_start = rx0 < 0 ? 0 : rx0;
    int x_end   = rx1 > SCREEN_W ? SCREEN_W : rx1;
    if (x_start >= x_end) return;
    for (int y_full = y_start; y_full < y_end; y_full++) {
        int y_local = y_full - band_y0;
        for (int x = x_start; x < x_end; x++) {
            band_px((uint16_t *)g_band_buf, y_local, x, color);
        }
    }
}

/* Real circle (dx²+dy²<=r²), not the diamond approximation used by the
 * target overlay in game_core.c (private to compute_target_draw(), and
 * anyway the gun drawing is platform presentation,
 * not gameplay -- same criterion as fill_rect_band()/render_gun_on_band()).
 * Same pattern/signature as fill_rect_band(): full-screen coords,
 * clipped to the band [band_y0, band_y0+BAND_H), writes to g_band_buf. */
static void fill_circle_band(int band_y0, int cx, int cy, int radius, uint16_t color) {
    int y_start = (cy - radius) > band_y0 ? (cy - radius) : band_y0;
    int y_end   = (cy + radius) < band_y0 + BAND_H ? (cy + radius) : band_y0 + BAND_H - 1;
    for (int y_full = y_start; y_full <= y_end; y_full++) {
        int dy = y_full - cy;
        int y_local = y_full - band_y0;
        for (int x = cx - radius; x <= cx + radius; x++) {
            if (x < 0 || x >= SCREEN_W) continue;
            int dx = x - cx;
            if (dx * dx + dy * dy <= radius * radius) {
                band_px((uint16_t *)g_band_buf, y_local, x, color);
            }
        }
    }
}

static void render_gun_on_band(int band_y0, uint32_t now_ms) {
    /* Shot kick: game_core_gun_is_kicked() queries g_gun_fire_until_ms
     * (private to game_core.c, armed in game_core_try_fire()). It is evaluated on
     * each call (normal cycle or gun_force_refresh()) against now_ms -- there
     * is no timer/callback of its own to "turn off" the kick, the condition
     * simply stops being met on its own after GUN_FIRE_MS. The muzzle
     * flash (below) uses the SAME condition/window, with no timing of its own. */
    int kick = game_core_gun_is_kicked(now_ms) ? GUN_KICK_Y : 0;

    /* Muzzle flash drawn BEFORE barrel/sight/body on purpose: this way it
     * ends up "underneath" the gun's opaque geometry and only the part
     * that sticks out above the sight shows (muzzle_y = GUN_SIGHT_Y0-4),
     * instead of covering the sight/barrel from above -- the intended effect is that
     * the flash comes out of the barrel, not floating in front of the gun. Large
     * yellow behind, small white on top (covers the center of the yellow). */
    if (game_core_gun_is_kicked(now_ms)) {
        int muzzle_x = GUN_BASE_X;
        int muzzle_y = GUN_SIGHT_Y0 - 4 + kick;
        fill_circle_band(band_y0, muzzle_x, muzzle_y, 12, 0xFFE0); /* yellow */
        fill_circle_band(band_y0, muzzle_x, muzzle_y, 7, 0xFFFF);  /* white */
    }

    fill_rect_band(band_y0, GUN_BARREL_X0, GUN_BARREL_X1, GUN_BARREL_Y0 + kick, GUN_BARREL_Y1 + kick, GUN_BODY_COLOR);
    fill_rect_band(band_y0, GUN_SIGHT_X0, GUN_SIGHT_X1, GUN_SIGHT_Y0 + kick, GUN_SIGHT_Y1 + kick, GUN_SIGHT_COLOR);
    fill_rect_band(band_y0, GUN_BODY_X0, GUN_BODY_X1, GUN_BODY_Y0 + kick, GUN_BODY_Y1 + kick, GUN_LIGHT_COLOR);

    /* Grip: trapezoid, not a rectangle -- half-width per row, clipped
     * to the real bottom edge of the screen (SCREEN_H), not to the theoretical Y1_FULL
     * used only as a reference for the interpolation slope. */
    int grip_y0 = GUN_GRIP_Y0 + kick;
    int y_start = grip_y0 > band_y0 ? grip_y0 : band_y0;
    int y_end   = SCREEN_H < band_y0 + BAND_H ? SCREEN_H : band_y0 + BAND_H;
    for (int y_full = y_start; y_full < y_end; y_full++) {
        int y_local = y_full - band_y0;
        int halfw = GUN_GRIP_HALFW0 + ((GUN_GRIP_HALFW1 - GUN_GRIP_HALFW0) * (y_full - grip_y0))
                    / (GUN_GRIP_Y1_FULL - GUN_GRIP_Y0);
        int x0 = GUN_BASE_X - halfw;
        int x1 = GUN_BASE_X + halfw;
        if (x0 < 0) x0 = 0;
        if (x1 > SCREEN_W) x1 = SCREEN_W;
        for (int x = x0; x < x1; x++) {
            band_px((uint16_t *)g_band_buf, y_local, x, GUN_DARK_COLOR);
        }
    }
}

/* Expands 2x nearest-neighbor, IN-PLACE, the logical region that
 * game_core_render_band()/render_gun_on_band() just filled (BAND_H
 * rows x SCREEN_W columns, packed with no gaps at the start of
 * g_band_buf, stride SCREEN_W) into the full physical layout the
 * panel expects (PHYS_BAND_H rows x PHYS_W columns, SAME buffer, stride
 * PHYS_W = 2*SCREEN_W).
 *
 * It walks from the LAST logical row/column to the FIRST on purpose:
 * the destination of each logical pixel (a 2x2 block in physical coordinates)
 * always lands at a buffer index >= that of any logical pixel
 * not yet read -- the destination physical row grows twice as fast as
 * the source logical row (PHYS_W = 2*SCREEN_W), so going in reverse
 * guarantees that a source that still needs to be read is never overwritten. Going
 * FORWARD would do exactly that: the destination block of logical row 0, for
 * example, physically occupies rows 0-1 with stride 360 (indices
 * 0-719), which overlap the raw source data of logical rows
 * 1-3 (packed with stride 180, indices 180-719) -- if those
 * rows had not been read yet, they would be lost. */
static void upscale_band_2x_inplace(uint16_t *buf) {
    for (int y = BAND_H - 1; y >= 0; y--) {
        for (int x = SCREEN_W - 1; x >= 0; x--) {
            uint16_t px = buf[y * SCREEN_W + x];
            int py0 = 2 * y, py1 = py0 + 1;
            int px0 = 2 * x, px1 = px0 + 1;
            buf[py0 * PHYS_W + px0] = px;
            buf[py0 * PHYS_W + px1] = px;
            buf[py1 * PHYS_W + px0] = px;
            buf[py1 * PHYS_W + px1] = px;
        }
    }
}

/* Forces the redraw + IMMEDIATE transfer of the bands where the gun lives
 * (GUN_BAND_FIRST..GUN_BAND_LAST), outside the normal turn of the 18-band
 * cycle -- called from game_frame_cb() when game_core_consume_fired()
 * returns true. Without this, the GUN_FIRE_MS (90ms) kick is almost never seen:
 * those bands only get their turn once per full lap of the cycle
 * (18 * BAND_PERIOD_MS ~= 216ms), more than enough for the kick to have
 * already expired. It is a single one-off refresh AT THE INSTANT of the shot
 * -- not a pattern repeated on every tick while the kick is active
 * (that would indeed break the already validated CPU budget); FIRE_DEBOUNCE_MS
 * (in game_core.c) already limits the rate of fire (and therefore of
 * these bursts) to at most one every 150ms.
 *
 * It explicitly reopens the write window (lcd_set_draw_area() +
 * kistart on the first band) instead of assuming the normal cycle's
 * window is already open -- same reason as in game_frame_cb(): not
 * depending on exactly where in the cycle the game was when the shot
 * was fired. It uses the same g_band_buf as the normal cycle; since it runs
 * synchronously inside game_frame_cb() (right after
 * game_core_advance() of this same tick), there is no concurrency with the
 * rest of the cycle -- on return, game_frame_cb() continues its normal course. */
static void gun_force_refresh(uint32_t now_ms) {
    lcd_set_draw_area(0, PHYS_W - 1, GUN_BAND_FIRST * PHYS_BAND_H, PHYS_H - 1);

    for (int band = GUN_BAND_FIRST; band <= GUN_BAND_LAST; band++) {
        int band_y0 = band * BAND_H;   /* LOGICAL row -- game_core_render_band() knows nothing about physical */
        game_core_render_band(band_y0, BAND_H, (uint16_t *)g_band_buf);
        render_gun_on_band(band_y0, now_ms);
        upscale_band_2x_inplace((uint16_t *)g_band_buf);

        int phys_y0 = band * PHYS_BAND_H;   /* PHYSICAL row -- real panel */
        int phys_y1 = phys_y0 + PHYS_BAND_H - 1;
        if (band == GUN_BAND_FIRST) {
            lcd_draw_kistart(g_band_buf, 0, PHYS_W - 1, phys_y0, phys_y1);
        } else {
            lcd_draw_continue(g_band_buf, 0, PHYS_W - 1, phys_y0, phys_y1);
        }
        lcd_wait_busy();
    }
}

/* ==================== Frame timer ==================== */

static void game_frame_cb(lv_timer_t *t) {
    (void)t;
    /* timer_get_ms() is the same timestamp function used by the rest of the
     * firmware (scanner: g_scanner_last_retry_ms, g_scanner_gatt_start_ms,
     * etc., all inside the lvgl_main_task loop). There is no distinct
     * "lv_timer-callback-safe" variant: lv_timer_handler() and
     * the lv_timer_cb_t callbacks run in the same context/task as that loop
     * (called from inside lv_timer_handler()), so it is the correct
     * function to use here too. */
    uint32_t now_ms = timer_get_ms();

    /* Spread over 1 band per tick (18 ticks = 1 full frame), with no
     * changes with respect to the design already validated on hardware. What changed is
     * ONLY how each already-rendered band is sent to the panel -- see the transfer
     * below and the architecture note at the top of the file.
     *
     * game_core_advance() is called ONCE PER FRAME, not per band -- this
     * is the only function in this file that decides "when a new
     * frame starts" (game_core.c has no concept of a band). The
     * firing debounce/rate lives inside game_core_advance();
     * here we only read+clear the hardware fire flag (g_game_fire_req,
     * single-pulse event) and read (without clearing) the movement one
     * (g_game_move_req, level -- see the note next to its declaration), both
     * set by keypad_read(). */
    if (g_game_band == 0) {
        bool fire_req = g_game_fire_req != 0;
        g_game_fire_req = 0;
        bool move_forward = g_game_move_req != 0;
        game_core_advance(now_ms, fire_req, move_forward);

        /* Pull, not callback: game_core.c never calls hardware directly --
         * we query here whether the advance() above resolved a shot,
         * to update the label (LVGL) and force the immediate refresh
         * of the gun, same as try_fire() did before this split. */
        if (game_core_consume_fired()) {
            if (g_game_score_lbl) {
                int total = TARGET_COUNT;
                int found = total - game_core_targets_remaining();
                if (game_core_is_complete()) {
                    lv_label_set_text_fmt(g_game_score_lbl, "%d/%d OK", found, total);
                } else {
                    lv_label_set_text_fmt(g_game_score_lbl, "%d/%d", found, total);
                }
            }
            gun_force_refresh(now_ms);
        }
    }

    int band_y0 = g_game_band * BAND_H;   /* LOGICAL row */
    game_core_render_band(band_y0, BAND_H, (uint16_t *)g_band_buf);
    render_gun_on_band(band_y0, now_ms);
    upscale_band_2x_inplace((uint16_t *)g_band_buf);

    /* Band 0 (rows 0-19) belongs to the score label (LVGL lv_obj, see
     * game_screen_open()) -- the raycaster computes it like any
     * other (above) so as not to complicate compute_columns()/render_band(), but
     * does NOT push it to the panel: writing it would overwrite the label's pixels every
     * time LVGL redraws them behind us, since outside the LVGL pipeline
     * there is no compositing between our raw bytes and its label.
     *
     * For bands 1..17 (rows 20-359, exactly the window opened
     * in game_screen_open()): band 1 is the first transfer of each frame ->
     * lcd_set_draw_area() again there to make sure the controller's internal
     * write pointer returns to the exact start of the window
     * (row 20) before lcd_draw_kistart() -- we do not assume the
     * controller wraps around automatically between successive frames, even
     * though 17 bands * 20 rows = 340 rows matches exactly the
     * height of the window. Bands 2..17 continue the same transfer with
     * lcd_draw_continue(). lcd_wait_busy() is mandatory before touching
     * g_band_buf again on the next tick (lcd_draw_kistart/continue are
     * non-blocking) -- same pattern as board_ac707n_demo.c. */
    if (g_game_band != 0) {
        int phys_y0 = g_game_band * PHYS_BAND_H;   /* PHYSICAL row */
        int phys_y1 = phys_y0 + PHYS_BAND_H - 1;
        if (g_game_band == 1) {
            /* FULL window of the game area (rows 20-359), not the
             * range of this band -- same error as the bug reported on
             * hardware: passing here the (y0,y1) of band 1 (20,39) instead of
             * the total range (BAND_H, SCREEN_H-1) left the controller
             * with an addressable window of only 20 rows, so
             * everything that arrived afterwards via lcd_draw_continue() with `y`
             * outside those 20 rows (bands 2-17) ended up outside the declared
             * area and was never actually positioned -- the only thing
             * visible on screen ended up being the content of
             * band 1, always repainted in that same fixed strip. See
             * board_ac707n_demo.c:989: there lcd_set_draw_area() receives the
             * limits of the WHOLE image (0, GATITO_H-1), and the `y,y+rows-1`
             * of each subsequent lcd_draw_kistart()/lcd_draw_continue() are
             * sub-ranges INSIDE that already declared window -- they do not
             * redefine it. */
            lcd_set_draw_area(0, PHYS_W - 1, PHYS_BAND_H, PHYS_H - 1);
            lcd_draw_kistart(g_band_buf, 0, PHYS_W - 1, phys_y0, phys_y1);
        } else {
            lcd_draw_continue(g_band_buf, 0, PHYS_W - 1, phys_y0, phys_y1);
        }
        lcd_wait_busy();
    }

    g_game_band++;
    if (g_game_band >= NUM_BANDS) {
        g_game_band = 0;
    }
}

/* ==================== Touch drag -> yaw ==================== */

static lv_point_t g_drag_last;
/* Fractional-remainder accumulator (Bresenham-style pattern) -- without this,
 * dx*256/(360*3) truncates to 0 for |dx|<5px, and a slow drag (many
 * small-dx events) does not rotate anything. See the same pattern in
 * sim/platform_sdl.c. It is reset on each LV_EVENT_PRESSED so as not to
 * carry over the remainder of a previous drag into a new one. */
static int32_t g_drag_accum_q8x256;

static void game_drag_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_get_act(), &p);

    if (code == LV_EVENT_PRESSED) {
        g_drag_last = p;
        g_drag_accum_q8x256 = 0;
    } else if (code == LV_EVENT_PRESSING) {
        int dx = p.x - g_drag_last.x;
        if (dx != 0) {
            /* sensitivity: ~1 degree (0.7 in q8 units) every 3px of drag.
             * Adjust to taste once tested on hardware. Remainder of the
             * division accumulated between events (g_drag_accum_q8x256) instead
             * of discarded -- see the note above. */
            g_drag_accum_q8x256 += dx * 256;
            int16_t delta_q8 = (int16_t)(g_drag_accum_q8x256 / (360 * 3));
            g_drag_accum_q8x256 -= (int32_t)delta_q8 * (360 * 3);
            g_yaw_q8 = (uint8_t)(g_yaw_q8 + delta_q8);
            g_drag_last = p;
        }
    }
    /* LV_EVENT_RELEASED: no-op, the drag was already applied incrementally.
     * The remainder of g_drag_accum_q8x256 (if any is left, <3px of
     * unapplied drag) is implicitly discarded: the next
     * LV_EVENT_PRESSED resets it to 0 before it is used again. */
}

/* ==================== Screen entry / exit ==================== */

/* Exit body without lv_event_t, so it can be called both from
 * game_back_cb() (via LVGL -- today only reachable outside an active
 * match, see the architecture note at the top of the file) and
 * directly from keypad_read() (lv_port_indev.c) for button 2's 15s escape
 * hatch, which is the ONLY real way out while
 * playing -- see game_force_exit() in badge_menu_shared.h. */
void game_force_exit(void) {
    g_game_active = 0;

    /* Stop the timer BEFORE releasing the buffers: game_frame_cb() runs
     * in the same context as lv_timer_handler() (see the note in
     * game_frame_cb()), so as long as the timer is alive a tick could
     * fire between the free() and the moment g_band_buf/g_col_cache
     * go back to NULL, leaving a use-after-free. lv_timer_del() guarantees
     * that there is no tick in progress or pending before continuing. */
    if (g_game_frame_timer) {
        lv_timer_del(g_game_frame_timer);
        g_game_frame_timer = NULL;
    }

    /* DIAGNOSTIC (temporary, no forced refresh -- see the investigation of
     * this session: lv_refr_now() is a no-op in this project because
     * lv_port_disp.c deletes disp->refr_timer, and there is no other
     * synchronous-refresh function already proven here). Best-effort: if lv_timer_handler()
     * already ran a cycle between this line and a freeze inside
     * the lcd_wait_busy() below, this text will remain visible on screen
     * as evidence of where it hung. If lcd_wait_busy() returns
     * fine, there is no need to revert it -- we continue to lv_scr_load() further
     * below anyway. */
    if (g_game_score_lbl) {
        lv_label_set_text(g_game_score_lbl, "EXIT:WAIT");
    }

    /* FIX: game_force_exit() can run with a band transfer
     * still in progress (lcd_draw_kistart()/lcd_draw_continue() are non-
     * blocking -- see dbi.h) if the escape hatch is detected mid
     * streaming cycle. Without this wait, the free() below could release
     * memory the DMA controller is still reading -- main
     * candidate identified in this session's audit for the freeze
     * reported on real hardware after using the escape hatch. */
    lcd_wait_busy();

    if (g_band_buf) {
        free(g_band_buf);
        g_band_buf = NULL;
    }
    if (g_col_cache) {
        free(g_col_cache);
        g_col_cache = NULL;
    }

    /* Return the display to a state LVGL can assume again, BEFORE
     * lv_scr_load(g_menu_scr) -- the game writes directly to GRAM
     * bypassing the LVGL pipeline entirely (see the architecture note
     * at the top of the file), so LVGL never learns that the controller's
     * write window was reduced to rows 20-359
     * (see game_screen_open()/game_frame_cb()) nor that the bookkeeping of
     * "what was already sent" did not go through its own driver. Same problem, in
     * spirit, as leaving screen-saver mode: something external touched the
     * display directly and LVGL needs an explicit resync before
     * taking control back (see lv_screen_recover() in lcd_lvgl_api.c, same
     * pattern, for the analogous case of waking from sleep).
     *
     * 1. GRAM window back to full screen -- the "default"
     *    state LVGL assumes, not the reduced one the game left. */
    lcd_set_draw_area(0, PHYS_W - 1, 0, PHYS_H - 1);

    /* 2. Invalidate the WHOLE screen for LVGL, to force a real full
     *    re-flush instead of trusting incremental bookkeeping that
     *    may have been left out of sync by our direct
     *    writes -- _lv_inv_area() is the same one used by lv_screen_recover()
     *    (same SDK file, same underlying problem) and is exposed via
     *    src/core/lv_refr.h, included by lvgl.h (already included above). */
    lv_area_t area_full = { .x1 = 0, .y1 = 0, .x2 = PHYS_W - 1, .y2 = PHYS_H - 1 };
    _lv_inv_area(NULL, &area_full);

    lv_scr_load(g_menu_scr);
    kp_set_menu();
}

static void game_back_cb(lv_event_t *e) {
    (void)e;
    game_force_exit();
}

void game_screen_build(lv_obj_t *parent_unused) {
    (void)parent_unused;

    g_game_scr = lv_obj_create(NULL);
    lv_obj_clear_flag(g_game_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(g_game_scr, lv_color_black(), 0);

    /* No lv_canvas: the raycaster writes directly to the panel's GRAM
     * (see the architecture note at the top of the file and game_frame_cb()).
     * The only lv_obj of this screen, besides the back button, is the
     * score label below. */

    g_game_score_lbl = lv_label_create(g_game_scr);
    lv_label_set_text_fmt(g_game_score_lbl, "0/%d", TARGET_COUNT);
    lv_obj_align(g_game_score_lbl, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_text_color(g_game_score_lbl, lv_color_white(), 0);

    /* invisible 1x1px button, same pattern as scanner_keytgt: LVGL focus
     * needed for the keyboard indev, even though the associated back-click
     * (game_back_cb) no longer happens during an active match (see the
     * architecture note at the top of the file). Buttons 1 (move forward) and 2
     * (fire) do NOT go through here during the game, they are intercepted in
     * keypad_read() before reaching LVGL. */
    g_game_keytgt = lv_btn_create(g_game_scr);
    lv_obj_set_size(g_game_keytgt, 1, 1);
    lv_obj_set_style_opa(g_game_keytgt, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(g_game_keytgt, game_back_cb, LV_EVENT_SHORT_CLICKED, NULL);

    /* drag registered over the whole screen, not just the canvas, so that
     * the gesture keeps working even if the finger leaves the visible band */
    lv_obj_add_event_cb(g_game_scr, game_drag_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(g_game_scr, game_drag_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(g_game_scr, game_drag_cb, LV_EVENT_RELEASED, NULL);
}

void game_screen_open(void) {
    targets_init();
    g_yaw_q8 = 0;
    g_shots = 0;
    g_game_fire_req = 0;
    g_game_move_req = 0;
    /* g_last_fire_ms/g_gun_fire_until_ms no longer exist here -- they live privately
     * in game_core.c. Not resetting them between sessions is harmless: timer_get_ms()
     * is monotonic since boot, so an old value from a previous session
     * is always "already expired" against the new (much larger) now_ms -- the
     * first shot and the first frame of the new session behave the same
     * as if they had been reset to 0. */
    g_game_band = 0;

    /* Requested only during the game session (see the note next to the
     * declaration of g_band_buf, above) -- zalloc() to leave them zeroed,
     * same as the static .bss they replace (compute_columns() fills
     * g_col_cache entirely before reading it, so the initial zero is not
     * strictly needed there, but it keeps the same behavior
     * as before in case something ends up reading it without a frame having run).
     * If the heap is not enough -- e.g. BLE active consuming memory
     * at the same time -- do not open the game: return to the menu by the same path
     * as game_force_exit(), without having started the frame timer
     * or marked g_game_active. game_force_exit() already tolerates one
     * of the two pointers being NULL (the free() calls are guarded with if),
     * so it is safe to reuse it here as-is for the partial cleanup. */
    g_band_buf = zalloc(BAND_BUF_SIZE);
    g_col_cache = zalloc(sizeof(col_cache_t) * SCREEN_W);
    if (!g_band_buf || !g_col_cache) {
        game_force_exit();
        return;
    }

    g_game_active = 1;

    /* lv_scr_load() first: it makes LVGL paint at once the black background of
     * g_game_scr (the screen's new background) and the score label in its
     * band 0 (rows 0-19). Only AFTER that does game_frame_cb()
     * (via the timer created below) start writing directly to the panel's GRAM
     * in the window [row 20, row PHYS_H-1] -- if we wrote before or
     * in parallel with LVGL's initial flush, that black background would cover
     * what we had already sent. The window starts at PHYS_BAND_H (20,
     * physical band, not to be confused with BAND_H=10 which is the logical band), not
     * at 0, to leave that first band entirely to the label -- outside
     * LVGL there is no compositing between our raw pixels and the
     * label's, so if the raycaster wrote there, it would eat it on every
     * frame (12ms*18 = ~216ms) without LVGL realizing it must redraw it
     * on top. game_frame_cb() never pushes band 0 to the panel for this
     * same reason -- it still computes it like the others (it does not complicate
     * render_band()/compute_columns()), it just does not send it. */
    lv_scr_load(g_game_scr);

    kp_set_one(g_game_keytgt);

    g_game_frame_timer = lv_timer_create(game_frame_cb, BAND_PERIOD_MS, NULL);
}
