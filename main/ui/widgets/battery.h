#pragma once

#include "device.h"
#include "lvgl.h"
#include "ui_theme.h"

/* ------------------------------------------------------------------
 * 电量指示色。档位阈值写在 ui_battery_color() 里，这里只放颜色。
 * ------------------------------------------------------------------ */
#define Color_BATTERY_TRACK 0x31A7  // 电量格的空槽 #34343E
#define Color_BATTERY_TEXT 0xD6BB   // 百分比文字 #D5D4DF
#define Color_BATTERY_HIGH 0x7EF4   // 60% 及以上（绿） #78DFA0
#define Color_BATTERY_MID 0xF5EA    // 20%~59%（橙） #F2BF54
#define Color_BATTERY_LOW 0xFB2C    // 20% 以下（红） #FF6767

typedef struct {
    lv_obj_t *body, *tip, *bars[4], *charge_clip;
} ui_battery_t;

typedef struct {
    ui_battery_t battery;
    lv_obj_t *hitbox, *percent;
} ui_battery_badge_t;

ui_battery_t ui_battery_create(lv_obj_t *parent, int x, int y, int scale, uint32_t rgb565);
void ui_battery_track_power(buddy_power_t power);
uint32_t ui_battery_color(buddy_power_t power);
void ui_battery_percent(char out[12], buddy_power_t power);
void ui_battery_update(const ui_battery_t *view, buddy_power_t power);
ui_battery_badge_t ui_battery_badge_create(lv_obj_t *header);
void ui_battery_badge_update(const ui_battery_badge_t *badge, buddy_power_t power);
