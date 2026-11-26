#pragma once

#include <time.h>
#include "lvgl.h"
#include "ui_theme.h"

/* ------------------------------------------------------------------
 * 待机页（模拟翻页时钟）专用色
 * ------------------------------------------------------------------ */
#define Color_STANDBY_DIGIT_TOP 0xD6BC // 大数字上半（上 4 行） #D7D7E4
#define Color_STANDBY_DIGIT_BOT 0xB5B9 // 大数字下半（下 3 行） #B7B7CA
#define Color_STANDBY_DATE 0xC61A      // 顶部日期 #C1C1D2
#define Color_STANDBY_FLIP 0x2946      // 翻页面板底色 #2A2A31
#define Color_STANDBY_FLIP_LOW 0x2104  // 翻页下半块（模拟翻页遮影） #202027
#define Color_STANDBY_COLON 0x9495     // 两个冒号点 #9090AA

typedef enum {
    UI_STANDBY_CLOCK_DEMO,
    UI_STANDBY_CLOCK_UNSET,
    UI_STANDBY_CLOCK_SYNCED,
    UI_STANDBY_CLOCK_HOLDOVER,
    UI_STANDBY_CLOCK_ESTIMATED,
} ui_standby_clock_mode_t;

void ui_standby_create(lv_obj_t *page);
void ui_standby_leave(void);
void ui_standby_update(const char clock[6], const struct tm *time, ui_standby_clock_mode_t mode);
