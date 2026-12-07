#pragma once

#include "lvgl.h"

typedef enum {
    UI_PAGE_HOME,
    UI_PAGE_DETAIL,
    UI_PAGE_SETTINGS,
    UI_PAGE_STANDBY,
    UI_PAGE_OFF,
    UI_PAGE_DEVICES,
    UI_PAGE_FIRMWARE,
    UI_PAGE_COUNT
} ui_page_id_t;

typedef enum {
    UI_SETTINGS_SHORTCUT_NONE,
    UI_SETTINGS_SHORTCUT_POWER,
    UI_SETTINGS_SHORTCUT_CONNECTION,
} ui_settings_shortcut_t;

/* Feedback for a committed short click, not for gestures or slider drags. */
void ui_click_feedback(void);

/* Clicks only queue navigation; the controller applies it on the next tick. */
void ui_nav_link(lv_obj_t *obj, ui_page_id_t target, int hit_slop);
void ui_nav_settings(lv_obj_t *obj, ui_settings_shortcut_t shortcut, int hit_slop);
