#pragma once

#include "battery.h"
#include "ui_nav.h"
#include "ui_theme.h"

/* ------------------------------------------------------------------
 * 顶栏专用色。顶栏底色 Color_HEADER_BG 和选中浮起面 Color_SELECTED
 * 放在 ui_theme.h，因为设置页的标签也要用同一个"选中"色。
 * ------------------------------------------------------------------ */
#define Color_HEADER_ICON 0xBD9E      // 13x13 像素图标 #B8B0F0
#define Color_HEADER_BTN 0x2106       // 图标按钮底色 #232235
#define Color_HEADER_BTN_EDGE 0x41CB  // 图标按钮描边 #413A58
#define Color_HEADER_BTN_PRESS 0x3149 // 图标按钮按下态 #302949
#define Color_HEADER_RULE 0x2947      // 顶栏底部分割线 #2C2939
#define Color_HEADER_TAB_LINE 0x9C5F  // 选中标签的下划线 #9B8BFF
#define UI_HEADER_H 36               // 含底部 1 逻辑像素分割线

typedef struct {
    ui_battery_badge_t badge;
} ui_ds_header_t;

/* Fixed outer controls, horizontally scrollable primary tabs. */
void ui_ds_header_create(lv_obj_t *page, ui_ds_header_t *view, ui_page_id_t selected);
void ui_ds_header_switch(ui_page_id_t from, ui_page_id_t to);
bool ui_ds_header_tabs_contain(const lv_point_t *point);
void ui_ds_header_update(const ui_ds_header_t *view, buddy_power_t power);
void ui_settings_header_create(lv_obj_t *page, ui_battery_badge_t *badge);
