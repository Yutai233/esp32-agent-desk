#pragma once

#include "lvgl.h"
#include "whale_assets.h"

/* Workbench renders the first 60 source rows, ending at the desk line. */
enum {
    UI_WHALE_VISIBLE_ROWS = 60,
    UI_WHALE_SCALE_NUM = 4,
    UI_WHALE_SCALE_DEN = 3,
    UI_WHALE_W = WHALE_W * UI_WHALE_SCALE_NUM / UI_WHALE_SCALE_DEN,
    UI_WHALE_H = UI_WHALE_VISIBLE_ROWS * UI_WHALE_SCALE_NUM / UI_WHALE_SCALE_DEN,
};

/* Singleton canvas: fixed size, backed by one PSRAM allocation on the board. */
void ui_whale_create(lv_obj_t *parent, uint16_t bg_rgb565);
void ui_whale_show(uint16_t frame_id);
