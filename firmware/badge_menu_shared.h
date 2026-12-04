/* SPDX-License-Identifier: MIT */
#ifndef BADGE_MENU_SHARED_H
#define BADGE_MENU_SHARED_H
#include "lvgl.h"
extern lv_obj_t *g_menu_scr;
extern void kp_set_menu(void);
extern void kp_set_one(lv_obj_t *o);
/* Exits Target Practice back to the menu without an lv_event_t — callable
 * directly from keypad_read() (lv_port_indev.c) as a watchdog-style escape
 * hatch, independent of whether game_frame_cb()/LVGL events are keeping up. */
extern void game_force_exit(void);
#endif
