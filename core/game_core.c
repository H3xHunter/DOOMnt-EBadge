/* SPDX-License-Identifier: MIT */
/*
 * game_core.c — Pure logic of the badge's raycaster shooting gallery.
 *
 * No LVGL/SDK/hardware dependencies -- see the architecture note in
 * game_core.h. Moved as-is from game_screen.c (same behavior,
 * no logic changes), as the first step of the logic/hardware split
 * so this file can be shared with the SDL2 simulator (symlink in sim/).
 */

#include "game_core.h"

/* ==================== Sine table / trigonometry ====================
 * Private to this file: nothing outside game_core.c calls fx_sin()/fx_cos()
 * directly today (only cast_ray(), right here). */

/* Precomputed sine table, 256 entries for a full circle (Q16.16).
 * cos(a) = sin(a + 64) within the same table (90 degree offset = 64/256).
 * Generated offline with:
 *   python3 -c "import math; print([round(math.sin(i*2*math.pi/256)*65536) for i in range(256)])"
 */
static const fx_t g_sin_table[256] = {
    0, 1608, 3216, 4821, 6424, 8022, 9616, 11204,
    12785, 14359, 15924, 17479, 19024, 20557, 22078, 23586,
    25080, 26558, 28020, 29466, 30893, 32303, 33692, 35062,
    36410, 37736, 39040, 40320, 41576, 42806, 44011, 45190,
    46341, 47464, 48559, 49624, 50660, 51665, 52639, 53581,
    54491, 55368, 56212, 57022, 57798, 58538, 59244, 59914,
    60547, 61145, 61705, 62228, 62714, 63162, 63572, 63944,
    64277, 64571, 64827, 65043, 65220, 65358, 65457, 65516,
    65536, 65516, 65457, 65358, 65220, 65043, 64827, 64571,
    64277, 63944, 63572, 63162, 62714, 62228, 61705, 61145,
    60547, 59914, 59244, 58538, 57798, 57022, 56212, 55368,
    54491, 53581, 52639, 51665, 50660, 49624, 48559, 47464,
    46341, 45190, 44011, 42806, 41576, 40320, 39040, 37736,
    36410, 35062, 33692, 32303, 30893, 29466, 28020, 26558,
    25080, 23586, 22078, 20557, 19024, 17479, 15924, 14359,
    12785, 11204, 9616, 8022, 6424, 4821, 3216, 1608,
    0, -1608, -3216, -4821, -6424, -8022, -9616, -11204,
    -12785, -14359, -15924, -17479, -19024, -20557, -22078, -23586,
    -25080, -26558, -28020, -29466, -30893, -32303, -33692, -35062,
    -36410, -37736, -39040, -40320, -41576, -42806, -44011, -45190,
    -46341, -47464, -48559, -49624, -50660, -51665, -52639, -53581,
    -54491, -55368, -56212, -57022, -57798, -58538, -59244, -59914,
    -60547, -61145, -61705, -62228, -62714, -63162, -63572, -63944,
    -64277, -64571, -64827, -65043, -65220, -65358, -65457, -65516,
    -65536, -65516, -65457, -65358, -65220, -65043, -64827, -64571,
    -64277, -63944, -63572, -63162, -62714, -62228, -61705, -61145,
    -60547, -59914, -59244, -58538, -57798, -57022, -56212, -55368,
    -54491, -53581, -52639, -51665, -50660, -49624, -48559, -47464,
    -46341, -45190, -44011, -42806, -41576, -40320, -39040, -37736,
    -36410, -35062, -33692, -32303, -30893, -29466, -28020, -26558,
    -25080, -23586, -22078, -20557, -19024, -17479, -15924, -14359,
    -12785, -11204, -9616, -8022, -6424, -4821, -3216, -1608,
};

static fx_t fx_sin(uint8_t angle_q8) {
    return g_sin_table[angle_q8 & 0xFF];
}
static fx_t fx_cos(uint8_t angle_q8) {
    return g_sin_table[(angle_q8 + 64) & 0xFF];
}

/* Angle (0-255) of the vector (dx, dy) -- linear sweep over the 256
 * entries of g_sin_table looking for the one that maximizes the dot product
 * with (dx, dy), instead of a real atan2 (there is no libm/FPU on the pi32v2,
 * see the Q16.16 fixed-point design decision above). A bisection-style
 * approach does not work here: the domain is circular (the sign of the cross
 * product changes twice per full turn, not once), so a plain bisection does
 * not converge without reducing to an octant first -- the full sweep
 * is correct by construction, without that edge case, and its cost (256
 * table lookups) is trivial compared to the `MAX_DDA_STEPS *
 * SCREEN_W` steps that cast_ray()/compute_columns() already run every frame
 * (measured empirically, see the comment in compute_target_draw()). */
static uint8_t angle_from_vector_q8(fx_t dx, fx_t dy) {
    /* Start with a=0 instead of a sentinel -1000000<<16 (overflows fx_t,
     * and shifting a negative is UB in C) -- this way the worst possible case
     * is already a real candidate. */
    fx_t best_dot = FX_MUL(fx_cos(0), dx) + FX_MUL(fx_sin(0), dy);
    uint8_t best_angle = 0;
    for (int a = 1; a < 256; a++) {
        fx_t dot = FX_MUL(fx_cos((uint8_t)a), dx) + FX_MUL(fx_sin((uint8_t)a), dy);
        if (dot > best_dot) {
            best_dot = dot;
            best_angle = (uint8_t)a;
        }
    }
    return best_angle;
}

/* "Digit by digit" integer square root (no floats, no division) over
 * a 64-bit integer -- needed because dx*dx+dy*dy in Q16.16 exceeds
 * 32 bits (see fx_dist()). Classic algorithm, O(32) iterations. */
static uint32_t isqrt64(uint64_t n) {
    uint64_t res = 0;
    uint64_t bit = (uint64_t)1 << 62;
    while (bit > n) bit >>= 2;
    while (bit != 0) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)res;
}

/* Real Euclidean distance between two points separated by (dx, dy), in
 * Q16.16. dx/dy are Q16.16 (16 fractional bits): dx*dx+dy*dy fits in
 * int64 (Q16.16 squared = conceptual Q32.32), and sqrt(D² * 65536²) =
 * D * 65536 -- the root of that sum ALREADY gives the result in Q16.16
 * directly, with no rescaling. */
static fx_t fx_dist(fx_t dx, fx_t dy) {
    int64_t sq = (int64_t)dx * dx + (int64_t)dy * dy;
    return (fx_t)isqrt64((uint64_t)sq);
}

/* ==================== Map (flash, not RAM) ==================== */

static const uint8_t g_map[MAP_SIZE * MAP_SIZE] = {
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,0,2,2,0,0,0,0,0,0,0,0,2,2,0,1,
    1,0,2,0,0,0,0,0,0,0,0,0,0,2,0,1,
    1,0,0,0,0,3,3,0,0,3,3,0,0,0,0,1,
    1,0,0,0,0,3,0,0,0,0,3,0,0,0,0,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,0,0,0,0,3,0,0,0,0,3,0,0,0,0,1,
    1,0,0,0,0,3,3,0,0,3,3,0,0,0,0,1,
    1,0,2,0,0,0,0,0,0,0,0,0,0,2,0,1,
    1,0,2,2,0,0,0,0,0,0,0,0,2,2,0,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
};

static inline uint8_t map_get(int x, int y) {
    if (x < 0 || x >= MAP_SIZE || y < 0 || y >= MAP_SIZE) return 1;
    return g_map[y * MAP_SIZE + x];
}

typedef struct { uint16_t light; uint16_t dark; } wall_colorset_t;
/* Precomputed RGB565, "Doom" palette (cool grays + accents) -- original
 * RGB888 values, converted with rgb565 = ((r>>3)<<11)|((g>>2)<<5)|(b>>3):
 *   1: light #6B7280 -> 0x6B90   dark #3F4650 -> 0x3A2A
 *   2: light #7A6A55 -> 0x7B4A   dark #463C30 -> 0x41E6
 *   3: light #4A5560 -> 0x4AAC   dark #2B3238 -> 0x2987
 */
static const wall_colorset_t g_wall_colors[4] = {
    {0x0000, 0x0000}, /* 0: unused, empty */
    {0x6B90, 0x3A2A}, /* 1 */
    {0x7B4A, 0x41E6}, /* 2 */
    {0x4AAC, 0x2987}, /* 3 */
};

#define CAMERA_X_FX  FX_FROM_INT(8)
#define CAMERA_Y_FX  FX_FROM_INT(8)

/* ==================== Game state ==================== */

target_t g_targets[TARGET_COUNT];
uint8_t  g_yaw_q8;
uint16_t g_shots;

fx_t g_player_x_fx = CAMERA_X_FX;
fx_t g_player_y_fx = CAMERA_Y_FX;

col_cache_t *g_col_cache;

/* now_ms of the previous advance() -- 0 = "no data yet" (just
 * reset in targets_init(), or first call of a new session).
 * See player_try_move_forward()/PLAYER_MAX_DELTA_MS further below. */
static uint32_t g_last_advance_ms;

/* ==================== DDA raycasting ==================== */

typedef struct {
    fx_t dist;
    uint8_t side;
    uint8_t wall_type;
} ray_hit_t;

static ray_hit_t cast_ray(fx_t origin_x, fx_t origin_y, uint8_t angle_q8) {
    fx_t dir_x = fx_cos(angle_q8);
    fx_t dir_y = fx_sin(angle_q8);

    int map_x = FX_TO_INT(origin_x);
    int map_y = FX_TO_INT(origin_y);

    fx_t delta_dist_x = (dir_x == 0) ? FX_FROM_INT(1000) : (FX_DIV(FX_ONE, dir_x) < 0 ? -FX_DIV(FX_ONE, dir_x) : FX_DIV(FX_ONE, dir_x));
    fx_t delta_dist_y = (dir_y == 0) ? FX_FROM_INT(1000) : (FX_DIV(FX_ONE, dir_y) < 0 ? -FX_DIV(FX_ONE, dir_y) : FX_DIV(FX_ONE, dir_y));

    int step_x, step_y;
    fx_t side_dist_x, side_dist_y;

    if (dir_x < 0) {
        step_x = -1;
        side_dist_x = FX_MUL(origin_x - FX_FROM_INT(map_x), delta_dist_x);
    } else {
        step_x = 1;
        side_dist_x = FX_MUL(FX_FROM_INT(map_x + 1) - origin_x, delta_dist_x);
    }
    if (dir_y < 0) {
        step_y = -1;
        side_dist_y = FX_MUL(origin_y - FX_FROM_INT(map_y), delta_dist_y);
    } else {
        step_y = 1;
        side_dist_y = FX_MUL(FX_FROM_INT(map_y + 1) - origin_y, delta_dist_y);
    }

    uint8_t side = 0, wall_type = 0;
    int steps = 0;
    while (wall_type == 0 && steps < MAX_DDA_STEPS) {
        if (side_dist_x < side_dist_y) {
            side_dist_x += delta_dist_x;
            map_x += step_x;
            side = 0;
        } else {
            side_dist_y += delta_dist_y;
            map_y += step_y;
            side = 1;
        }
        wall_type = map_get(map_x, map_y);
        steps++;
    }

    fx_t perp_dist;
    if (side == 0) {
        perp_dist = FX_DIV(FX_FROM_INT(map_x) - origin_x + FX_FROM_INT((1 - step_x) / 2), dir_x);
    } else {
        perp_dist = FX_DIV(FX_FROM_INT(map_y) - origin_y + FX_FROM_INT((1 - step_y) / 2), dir_y);
    }
    if (perp_dist < 0) perp_dist = -perp_dist;
    if (perp_dist < FX_FROM_FLOAT(0.1f)) perp_dist = FX_FROM_FLOAT(0.1f);

    ray_hit_t hit = { .dist = perp_dist, .side = side, .wall_type = wall_type };
    return hit;
}

/* Normalizes a signed relative angle (approx. range ±FOV/2 in Q8 units,
 * may come in negative from `col - FOV/2`) to a valid index 0-255 of
 * g_sin_table, with wrap-around. Makes the contract explicit: a signed
 * delta goes in, an unsigned index 0-255 comes out. */
static inline uint8_t wrap_angle_q8(int32_t signed_delta_q8) {
    return (uint8_t)(((signed_delta_q8 % 256) + 256) % 256);
}

/* Private: nobody outside game_core_advance() calls it anymore (it used to be
 * called directly by game_frame_cb(), in game_screen.c). */
static void compute_columns(void) {
    uint8_t fov_q8 = (uint8_t)((FOV_DEG * 256) / 360);

    for (int col = 0; col < SCREEN_W; col++) {
        int32_t rel_q8 = (((int32_t)col * fov_q8) / SCREEN_W) - (fov_q8 / 2);
        uint8_t ray_angle_q8 = wrap_angle_q8((int32_t)g_yaw_q8 + rel_q8);

        ray_hit_t hit = cast_ray(g_player_x_fx, g_player_y_fx, ray_angle_q8);

        /* Fisheye correction: dist * cos(rel), where rel is the angle
         * RELATIVE to the camera axis (not the absolute angle ray_angle_q8).
         * rel_q8 can be negative (columns to the left of center) —
         * it must be normalized to 0-255 BEFORE indexing the table, just like
         * ray_angle_q8 above. */
        uint8_t rel_angle_idx = wrap_angle_q8(rel_q8);
        fx_t corrected = FX_MUL(hit.dist, fx_cos(rel_angle_idx));
        if (corrected < FX_FROM_FLOAT(0.05f)) corrected = FX_FROM_FLOAT(0.05f);

        int wall_h = FX_TO_INT(FX_DIV(FX_FROM_INT(WALL_HEIGHT_SCALE), corrected));
        if (wall_h > SCREEN_H) wall_h = SCREEN_H;
        int draw_start_full = (SCREEN_H - wall_h) / 2; /* full-screen coords */
        int draw_end_full = draw_start_full + wall_h;

        uint16_t color = (hit.side == 1)
            ? g_wall_colors[hit.wall_type].dark
            : g_wall_colors[hit.wall_type].light;

        g_col_cache[col].draw_start_full = draw_start_full;
        g_col_cache[col].draw_end_full = draw_end_full;
        g_col_cache[col].color = color;
        g_col_cache[col].wall_dist_fx = hit.dist; /* raw, without anti-fisheye correction -- see the note in game_core.h */
    }
}

/* ==================== Targets ==================== */

/* Fixed positions, centered in the cell (x+0.5, y+0.5) -- 6 open points
 * (g_map == 0) of the 16x16 map, one per quadrant + 2 in the
 * north/south corridors, all >=5.6 cells from the spawn (8,8) and away from the
 * '2'/'3' wall pillars. No respawn: each one is turned off forever when
 * it is hit. */
static const float g_target_pos[TARGET_COUNT][2] = {
    { 3.5f,  3.5f}, /* NW */
    {12.5f,  3.5f}, /* NE */
    { 3.5f, 12.5f}, /* SW */
    {12.5f, 12.5f}, /* SE */
    { 8.5f,  1.5f}, /* N corridor */
    { 8.5f, 14.5f}, /* S corridor */
};

void targets_init(void) {
    for (int i = 0; i < TARGET_COUNT; i++) {
        g_targets[i].world_x_fx = FX_FROM_FLOAT(g_target_pos[i][0]);
        g_targets[i].world_y_fx = FX_FROM_FLOAT(g_target_pos[i][1]);
        g_targets[i].active = 1;
    }
    /* Reset of the player spawn -- targets_init() is already the full state
     * reset that game_screen_open() calls once when opening the
     * game, so the position lives here too instead of in a
     * new function. */
    g_player_x_fx = CAMERA_X_FX;
    g_player_y_fx = CAMERA_Y_FX;
    g_last_advance_ms = 0;   /* forces delta_ms=0 on the next advance() of this session */
}

/* Minimum angular difference between two Q8 angles (0-255 = 0-360°), in Q8.
 * Private: after moving try_fire()/render_targets_on_band() in here
 * (game_core_try_fire()/game_core_render_band()), nobody calls it anymore
 * from game_screen.c. */
static uint8_t angle_diff_q8(uint8_t a, uint8_t b) {
    uint8_t d = (a > b) ? (a - b) : (b - a);
    return (d > 128) ? (255 - d) : d;
}

/* ==================== Firing ====================
 * GUN_FIRE_MS: duration of the gun's visual kick after a shot --
 * gameplay/shot-presentation timing, not geometry (GUN_KICK_Y,
 * the pixel offset, stays in game_screen.c). Ported as-is
 * from the reference prototype (gunFrameUntilRef = now + 90). */
#define GUN_FIRE_MS  90

/* Rate of fire: how many ms must pass between accepted shots.
 * Treated as a gameplay rule (not a hardware protection) -- it lives
 * here, not in game_screen.c. */
#define FIRE_DEBOUNCE_MS 150

static uint32_t g_last_fire_ms;
static uint32_t g_gun_fire_until_ms;
static bool     g_fired_pending;  /* consumed by game_core_consume_fired() */

/* Resolves a shot: angular hit-test against the active targets,
 * score, respawn jitter of the hit target (if any), and arms the
 * gun's visual kick. Moved as-is from try_fire() in
 * game_screen.c -- only real change: it uses the received now_ms instead of
 * two separate calls to timer_get_ms() (one for the jitter, one
 * for the kick), with no observable difference (both happened within the
 * same synchronous execution). It does not touch hardware -- that (score label,
 * gun_force_refresh()) is decided by game_screen.c after querying
 * game_core_consume_fired(). */
static void game_core_try_fire(uint32_t now_ms) {
    g_shots++;
    uint8_t target_window_q8 = (uint8_t)((TARGET_HIT_DEG_Q8 * 256) / (360 * 256));
    if (target_window_q8 == 0) target_window_q8 = 2; /* minimum floor, avoids a 0 window */

    for (int i = 0; i < TARGET_COUNT; i++) {
        if (!g_targets[i].active) continue;
        fx_t dx = g_targets[i].world_x_fx - g_player_x_fx;
        fx_t dy = g_targets[i].world_y_fx - g_player_y_fx;
        uint8_t angle = angle_from_vector_q8(dx, dy);
        /* No distance limit and no line-of-sight (design decision
         * -- shooting gallery, not a serious shooter): the hit-test is 100%
         * angular, same as before, only that the angle is now computed
         * against the player's real position instead of coming fixed. A
         * target behind a wall is still shootable if the
         * angle matches -- occlusion only affects rendering (see
         * compute_target_draw()). */
        if (angle_diff_q8(g_yaw_q8, angle) <= target_window_q8) {
            g_targets[i].active = 0; /* no respawn: stays off forever */
            break; /* one shot, at most one target */
        }
    }

    /* Gun kick: on EVERY shot (hit or miss), same as the
     * prototype -- the "fire"/muzzleFlash frame is feedback of the TRIGGER,
     * not of the impact. */
    g_gun_fire_until_ms = now_ms + GUN_FIRE_MS;
    g_fired_pending = true;
}

/* ==================== Movement ====================
 * Speed as a rate (cells/second), not as a fixed displacement per
 * call -- game_core_advance() can run at an irregular cadence on the
 * real badge (LVGL scheduler jitter, already documented in earlier
 * audits of this project), so tying the displacement to "per
 * call" made the game feel much slower there than in the
 * simulator (stable 60fps). 3.0 cells/sec = the same perceived speed
 * the old design already gave (0.05 cells/call * 60
 * calls/sec in the simulator). */
#define PLAYER_SPEED_PER_SEC_FX  FX_FROM_FLOAT(3.0f)

/* Cap on the delta-time used to scale the displacement: without it,
 * a real stall (BLE, LVGL, whatever) followed by an advance() with a
 * huge delta_ms would move the player a large distance in one jump --
 * the collision below only checks the DESTINATION point, not the path
 * traveled, so a large jump could cross a wall
 * 1 cell thick without the collision noticing. 100ms cap = at
 * most 0.3 cells of jump (3.0 * 0.1), well below the minimum wall
 * thickness (1 cell). */
#define PLAYER_MAX_DELTA_MS  100

/* Simple collision: the player is a point (no radius), no sliding -- if the
 * destination cell is a wall, there is no movement at all that frame (not
 * even on the free axis). Iteration 1, deliberately minimalistic.
 *
 * delta_ms comes from game_core_advance() (real elapsed time, not
 * an assumed cadence). Displacement in Q16.16 by direct
 * multiplication -- (speed_fx * delta_ms) / 1000 -- with no remainder accumulator
 * (unlike the yaw accumulator in game_drag_cb()/platform_sdl.c,
 * which is needed because a drag of a few pixels truncates to 0): here
 * even delta_ms=1 gives a nonzero fx displacement
 * (3.0_fx * 1 / 1000 ≈ 196, ~0.003 cells), and the truncation error of
 * the integer division by 1000 is at most 1/65536 of a cell per call
 * -- far below what is perceptible, with no relevant cumulative bias. */
static void player_try_move_forward(uint32_t delta_ms) {
    fx_t dist_fx = FX_MUL(PLAYER_SPEED_PER_SEC_FX, FX_FROM_INT((int)delta_ms)) / 1000;
    fx_t dx = FX_MUL(dist_fx, fx_cos(g_yaw_q8));
    fx_t dy = FX_MUL(dist_fx, fx_sin(g_yaw_q8));
    fx_t new_x = g_player_x_fx + dx;
    fx_t new_y = g_player_y_fx + dy;

    if (map_get(FX_TO_INT(new_x), FX_TO_INT(new_y)) != 0) return;

    g_player_x_fx = new_x;
    g_player_y_fx = new_y;
}

/* ==================== Target rendering (cached, see note below) ==================== */

typedef struct {
    int  screen_x;
    int  size;
    bool visible;
} target_draw_t;

/* Result of compute_target_draw(), read by game_core_render_band().
 * Like g_col_cache: it is filled ONCE PER FRAME in game_core_advance(),
 * not per band -- game_core_render_band() is called 18 times per frame on
 * the real badge (once per 20px band); computing angle/distance in
 * there would have repeated the angle_from_vector_q8() sweep (256
 * lookups) 18 times per target per frame instead of 1. */
static target_draw_t g_target_draw[TARGET_COUNT];

/* Private: called from game_core_advance(), after compute_columns()
 * (it needs g_col_cache already filled for the occlusion). For each active
 * target: real angle/distance against the player, FOV cull, wall-occlusion
 * cull (comparing against wall_dist_fx of the corresponding column),
 * and sprite size by real distance. */
static void compute_target_draw(void) {
    uint8_t fov_q8 = (uint8_t)((FOV_DEG * 256) / 360);

    for (int i = 0; i < TARGET_COUNT; i++) {
        g_target_draw[i].visible = false;
        if (!g_targets[i].active) continue;

        fx_t dx = g_targets[i].world_x_fx - g_player_x_fx;
        fx_t dy = g_targets[i].world_y_fx - g_player_y_fx;
        uint8_t angle = angle_from_vector_q8(dx, dy);

        uint8_t diff = angle_diff_q8(g_yaw_q8, angle);
        if (diff > (fov_q8 / 2) + 4) continue; /* outside FOV */

        /* Same sign as rel_q8 in compute_columns(). */
        int8_t signed_diff = (uint8_t)(angle - g_yaw_q8);
        int screen_x = (SCREEN_W / 2) + ((int)signed_diff * SCREEN_W) / fov_q8;
        if (screen_x < 8 || screen_x >= SCREEN_W - 8) continue;

        fx_t target_dist = fx_dist(dx, dy);
        if (target_dist > g_col_cache[screen_x].wall_dist_fx) continue; /* hidden by wall */

        /* Recalibrated scale constant: the original (900) came from
         * when dist_fx was a fixed value between 5 and 7 cells -- with those
         * values 900/dist always saturated at 50 (900/7=128, already above
         * the clamp), so the sprite in practice NEVER
         * shrank (precisely the original reported bug: "they always looked
         * like the same distance"). With real distance varying
         * 0-20 cells on this map, 200 gives a truly visible range.
         * Numerator halved (100, was 200) for a sprite 2x smaller
         * at any resolution -- it is an absolute value in pixels, it does not
         * derive from SCREEN_W/H.
         *
         * No upper clamp: before (25) it saturated from ~4 cells, leaving
         * the sprite the same size between 1 and 4 cells of distance -- it
         * looked "stuck" when approaching. FX_TO_INT() truncates the distance to
         * whole cells, so 1 cell (dist_int=1) is already the minimum
         * measurable resolution: size saturates only there, at 100px (next line),
         * naturally -- no artificial clamp closer
         * is needed. The overlay in game_core_render_band() already clips
         * screen_x/size against the screen edges (SCREEN_W) and against
         * the requested strip [y0,y0+h), so a large size cannot
         * write outside buf no matter how close the
         * target is. */
        int dist_int = FX_TO_INT(target_dist);
        int size = 100 / (dist_int > 0 ? dist_int : 1);
        if (size < 4) size = 4;

        g_target_draw[i].screen_x = screen_x;
        g_target_draw[i].size = size;
        g_target_draw[i].visible = true;
    }
}

/* ==================== Tick API ==================== */

void game_core_advance(uint32_t now_ms, bool fire_req, bool move_forward) {
    /* real delta_ms since the previous advance(), not an assumed cadence
     * -- see player_try_move_forward()/PLAYER_MAX_DELTA_MS above. */
    uint32_t delta_ms = (g_last_advance_ms == 0) ? 0 : now_ms - g_last_advance_ms;
    if (delta_ms > PLAYER_MAX_DELTA_MS) delta_ms = PLAYER_MAX_DELTA_MS;
    g_last_advance_ms = now_ms;

    if (move_forward) {
        player_try_move_forward(delta_ms);
    }

    if (fire_req) {
        if (now_ms - g_last_fire_ms > FIRE_DEBOUNCE_MS) {
            g_last_fire_ms = now_ms;
            game_core_try_fire(now_ms);
        }
    }

    compute_columns();
    compute_target_draw();
}

bool game_core_consume_fired(void) {
    bool fired = g_fired_pending;
    g_fired_pending = false;
    return fired;
}

bool game_core_gun_is_kicked(uint32_t now_ms) {
    return now_ms < g_gun_fire_until_ms;
}

int game_core_targets_remaining(void) {
    int n = 0;
    for (int i = 0; i < TARGET_COUNT; i++) {
        if (g_targets[i].active) n++;
    }
    return n;
}

bool game_core_is_complete(void) {
    return game_core_targets_remaining() == 0;
}

/* Paints walls (from g_col_cache, already resolved by compute_columns()
 * inside game_core_advance()) + target overlay of the strip
 * [y0, y0+h). Merges what used to be render_band() +
 * render_targets_on_band() in game_screen.c -- moved as-is, with
 * band_h as an explicit parameter instead of the fixed #define BAND_H (so
 * that the simulator can request a single "band" the height of the whole
 * screen), and without the now_ms parameter that render_targets_on_band() had
 * (it was never used -- (void)now_ms in the original). */
void game_core_render_band(int y0, int h, uint16_t *buf) {
    for (int col = 0; col < SCREEN_W; col++) {
        int draw_start_full = g_col_cache[col].draw_start_full;
        int draw_end_full = g_col_cache[col].draw_end_full;
        uint16_t color = g_col_cache[col].color;

        for (int y_full = y0; y_full < y0 + h; y_full++) {
            int y_local = y_full - y0;
            uint16_t px;
            if (y_full < draw_start_full) {
                px = 0x2987; /* ceiling #2E3238 */
            } else if (y_full >= draw_end_full) {
                px = 0x10A3; /* floor #15171A */
            } else {
                px = color;
            }
            band_px(buf, y_local, col, px);
        }
    }

    /* Target overlay: circle per scanline, in FULL-screen coordinates
     * (not local to the strip) clipped to [y0, y0+h)
     * -- a large target (up to 50px) can span 2-3 bands of 20px,
     * so its geometry has to be computed entirely and the
     * result clipped at the end. screen_x/size/visible already come resolved by
     * compute_target_draw() (once per frame, not per band -- see the note
     * there) from game_core_advance(); here only the cache is read. */
    int horizon_y_full = SCREEN_H / 2;

    for (int i = 0; i < TARGET_COUNT; i++) {
        if (!g_target_draw[i].visible) continue;
        int screen_x = g_target_draw[i].screen_x;
        int size = g_target_draw[i].size;

        /* ABSOLUTE vertical range of the target, clipped to this strip. */
        int y_top_full = horizon_y_full - size / 2;
        int y_bot_full = horizon_y_full + size / 2;
        if (y_bot_full < y0 || y_top_full >= y0 + h) continue; /* does not touch this strip */
        int y_start = y_top_full > y0 ? y_top_full : y0;
        int y_end   = y_bot_full < y0 + h - 1 ? y_bot_full : y0 + h - 1;

        for (int py_full = y_start; py_full <= y_end; py_full++) {
            int dy = py_full - horizon_y_full;
            int py_local = py_full - y0;
            int half_w = size / 2 - (dy < 0 ? -dy : dy) / 2;
            for (int dx = -half_w; dx <= half_w; dx++) {
                int px_x = screen_x + dx;
                if (px_x < 0 || px_x >= SCREEN_W) continue;
                band_px(buf, py_local, px_x, 0xE926);
            }
        }
    }
}
