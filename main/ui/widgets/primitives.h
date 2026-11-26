#pragma once

#include "lvgl.h"
#include "ui_theme.h"

/* 颜色参数一律传 Color_xxx 宏（RGB565），由 ui_color() 展开成 lv_color_t。 */
#define Color_SHADOW 0x0020  // 卡片投影（右下偏移 2px 的暗底） #050506

lv_obj_t *ui_rect(lv_obj_t *parent, int x, int y, int w, int h, uint32_t rgb565);
void ui_border_color(lv_obj_t *obj, uint32_t rgb565);
lv_obj_t *ui_panel(lv_obj_t *parent, int x, int y, int w, int h);
lv_obj_t *ui_label(lv_obj_t *parent, int x, int y, int width, int size,
                   lv_text_align_t align, uint32_t rgb565, const char *text);
void ui_text(lv_obj_t *obj, const char *value);
void ui_text_color(lv_obj_t *obj, uint32_t rgb565);
void ui_fill_color(lv_obj_t *obj, uint32_t rgb565);
void ui_visible(lv_obj_t *obj, bool show);
void ui_draw_box(lv_layer_t *layer, const lv_area_t *obj, int x, int y, int w, int h,
                 uint32_t rgb565);

/* Non-interactive footer, below the scroll viewport. */
enum { UI_SCROLL_HINT_H = 12 };
typedef struct {
    lv_obj_t *obj;
    unsigned phase;
} ui_scroll_hint_t;
void ui_scroll_hint_create(ui_scroll_hint_t *hint, lv_obj_t *page, int y);
void ui_scroll_hint_update(ui_scroll_hint_t *hint, lv_obj_t *scroll, int64_t now_us);
