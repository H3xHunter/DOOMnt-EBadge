# Integration edits for the vendor SDK tree

Edits to four files that are **not** part of this folder. They are written as diffs against
"vanilla JieLi SDK (commit `d016768`) + Electronic Cats' badge-menu patch". Lines starting with
`+` were added, `-` removed, a leading space is unchanged context (max 2 lines).

`$SDK` = the JieLi SDK repo root (`e_badge_707_sdk_200`), `$L` = `$SDK/SDK/apps/common/ui/lvgl_v8`.

Prerequisite: this assumes the Electronic Cats badge-menu patch is already applied. Copy
`core/*` and `firmware/*.c|*.h` into `$L` first (see `install-into-sdk.sh`, which takes `$L` as its
argument, not the SDK root).

**Board: E87 only (two ADKEY buttons).** The edits below were checked on 2026-12-04 against Electronic
Cats `main` at `1802a88` (vanilla SDK `d016768`, `--board e87`): each snippet's "before" lines match
exactly once in the current vendor files, and a full build with all of them applied succeeds. Do not
use them for `--board dg01`: in `keypad_read()` that board's one-button branch comes before the code
you add in section 2 and returns early, so the game would get no move, fire or exit, and a short
press on its single-target keypad group would leave the game at once.

---

## 1. `$L/lvgl_main.c`

**a) Includes** (top of file, after `#include "lcd/lcd_lvgl_api.h"`). The wallpaper line only
changes its comment.

```diff
 #include "lcd/lcd_lvgl_api.h"
-#include "lock_wallpaper.h"             /* embedded 144x144 RGB565 lock-screen wallpaper */
+#include "lock_wallpaper.h"             /* embedded 96x96 indexed-8bit lock-screen wallpaper */
+#include "badge_menu_shared.h"           /* g_menu_scr / kp_set_menu / kp_set_one, shared with game_screen.c */
```

**b) Un-`static` three symbols** that `game_screen.c` uses (declared in `badge_menu_shared.h`).

```diff
-static lv_obj_t *g_menu_scr;
+lv_obj_t *g_menu_scr;
```
```diff
-static void kp_set_menu(void)
+void kp_set_menu(void)
```
```diff
-static void kp_set_one(lv_obj_t *o)
+void kp_set_one(lv_obj_t *o)
```

**c) Menu button array grows from 4 to 5** (file-scope, next to the other `g_*_btns`).

```diff
-static lv_obj_t *g_menu_btns[4];
+static lv_obj_t *g_menu_btns[5];
```

**d) Game entry callback**, placed right after `spoof_open_cb` and before `scanner_back_cb`.

```diff
 static void spoof_open_cb(lv_event_t *e)   { (void)e; g_scanner_spoof_intent = 1; scanner_screen_open(); }
 
+/* Target Practice: raycaster shooting-gallery mini-game, defined in game_screen.c. */
+extern void game_screen_build(lv_obj_t *parent_unused);
+extern void game_screen_open(void);
+static void game_open_cb(lv_event_t *e) { (void)e; game_screen_open(); }
+
 static void scanner_back_cb(lv_event_t *e)
```

**e) In `badge_menu_build()`**: fifth label, build the game screen, five buttons.

```diff
-    static const char *const items[4] = {
-        "Bluetooth Spoofing", "Bluetooth Mouse", "Bluetooth Scanner", "Settings"
+    static const char *const items[5] = {
+        "Bluetooth Spoofing", "Bluetooth Mouse", "Bluetooth Scanner", "Settings", "DOOM'nt"
     };
```
```diff
     }
 
+    /* Target Practice screen: raycaster mini-game, its own screen/timer/keytgt. */
+    game_screen_build(NULL);
+
     /* Menu screen: title + one button per tool. */
```
```diff
-    for (int i = 0; i < 4; i++) {
+    for (int i = 0; i < 5; i++) {
         lv_obj_t *btn = g_menu_btns[i] = lv_btn_create(scr);
-        lv_obj_set_size(btn, 280, 56);
-        lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 70 + i * 68);
-        /* item 1 = Mouse (trackpad), item 2 = Scanner, item 3 = Ajustes (settings), others = detail stub. */
-        lv_obj_add_event_cb(btn,
-                            i == 1 ? mouse_open_cb : (i == 2 ? scanner_open_cb : (i == 3 ? settings_open_cb : spoof_open_cb)),
-                            LV_EVENT_SHORT_CLICKED, (void *)items[i]);
+        lv_obj_set_size(btn, 280, 52);
+        lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 62 + i * 58);
+        lv_event_cb_t cb = (i == 1) ? mouse_open_cb
+                          : (i == 2) ? scanner_open_cb
+                          : (i == 3) ? settings_open_cb
+                          : (i == 4) ? game_open_cb
+                          : spoof_open_cb;
+        lv_obj_add_event_cb(btn, cb, LV_EVENT_SHORT_CLICKED, (void *)items[i]);
         lv_obj_t *lbl = lv_label_create(btn);
```

(The 58 px pitch keeps five buttons on the 360 px-tall panel; the old 68 px pitch overflowed.)

---

## 2. `$L/porting/lv_port_indev.c`

All changes are inside `keypad_read()`, under `#ifdef CONFIG_BADGE_MENU`. Button 1 (`KEY_AD_NUM0`)
becomes "advance" while the game is open; Button 2 (`KEY_AD_NUM1`) fires, and holding it 15 s calls
`game_force_exit()` (the only way out of the game).

**a) Declarations**, after `static uint32_t s_last = LV_KEY_ENTER;`:

```diff
     static uint32_t s_last = LV_KEY_ENTER;
+    static uint32_t s_fire_hold_start_ms = 0;   /* escape hatch: when Button 2 started being held */
     u8 kv = g_badge_adkey_kv;
     uint32_t lvkey = 0;
+    extern volatile unsigned char g_game_move_req;   /* level, set/cleared here each poll */
```

**b) Button 1 branch:**

```diff
     if (kv == KEY_AD_NUM0) {
-        lvkey = LV_KEY_ENTER;   /* Button 1 = select / back */
+        extern volatile unsigned char g_game_active;
+        if (g_game_active) {
+            g_game_move_req = 1;   /* advance while the game is open (no longer "back") */
+        } else {
+            lvkey = LV_KEY_ENTER;   /* select / back, outside the game */
+        }
     } else if (kv == KEY_AD_NUM1) {
```

**c) Button 2 branch**, after the existing `extern ... g_scanner_retry_req;` line:

```diff
         extern volatile unsigned char g_scanner_retry_req;
+        extern volatile unsigned char g_game_active;
+        extern volatile unsigned char g_game_fire_req;
+        extern void game_force_exit(void);
         if (g_scanner_detail_active) {
             g_scanner_retry_req = 1;
+        } else if (g_game_active) {
+            g_game_fire_req = 1;   /* Button 2 = fire */
+            uint32_t now_ms = timer_get_ms();
+            if (s_fire_hold_start_ms == 0) {
+                s_fire_hold_start_ms = now_ms;
+            } else if (now_ms - s_fire_hold_start_ms >= 15000) {
+                s_fire_hold_start_ms = 0;
+                game_force_exit();
+            }
         } else {
             lvkey = LV_KEY_NEXT;    /* Button 2 = navigate */
```

**d) Release handling**, right after the `if/else if (kv == ...)` chain and before `if (lvkey) {`:

```diff
     }
+    if (kv != KEY_AD_NUM1) {
+        s_fire_hold_start_ms = 0;   /* released -> cancel the hold count */
+    }
+    if (kv != KEY_AD_NUM0) {
+        g_game_move_req = 0;   /* released -> stop advancing */
+    }
     if (lvkey) {
```

---

## 3. `$SDK/SDK/build/Makefile.mk`

Add the two game sources to `c_SRC_FILES`, right after `lvgl_main.c` (the link step only sees
sources listed here, and `find objs -name '*.o'`, so the files must live inside the SDK tree).

```diff
 	apps/common/ui/lvgl_v8/lvgl_main.c \
+	apps/common/ui/lvgl_v8/game_screen.c \
+	apps/common/ui/lvgl_v8/game_core.c \
 	apps/common/ui/lvgl_v8/porting/lv_port_disp.c \
```

---

## 4. `$L/lock_wallpaper.h`

Generated file, not edited by hand: a 96x96 `LV_IMG_CF_INDEXED_8BIT` image (256-entry RGBA palette
plus one index byte per pixel, 10 240 bytes) exposed as `lock_wallpaper`, `LOCK_WP_W` and
`LOCK_WP_H`. Regenerate it with `assets/make_lock_wallpaper.py`:

```sh
python3 assets/make_lock_wallpaper.py <source.png> $L/lock_wallpaper.h --format indexed8 --size 96x96
```

The generated header includes `lvgl.h` and is included from `lvgl_main.c` (see 1a).
