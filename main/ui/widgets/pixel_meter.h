#pragma once

#include "pc_model.h"
#include "ui_theme.h"

#define UI_METER_W 40
#define UI_METER_H 44
#define UI_METER_FORMAT LV_COLOR_FORMAT_RGB565
#define UI_METER_BUF_BYTES LV_DRAW_BUF_SIZE(UI_PX(UI_METER_W), UI_PX(UI_METER_H), UI_METER_FORMAT)

/* Logical coordinates within a shared 40×44 meter. The caller owns the canvas. */
void ui_meter_base(lv_draw_buf_t *buf, unsigned permille, uint16_t accent);
void ui_meter_reading(lv_draw_buf_t *buf, int value, bool valid, bool percent, int unit_width_limit);
void ui_meter_aqi_reading(lv_draw_buf_t *buf, int aqi);
void ui_meter_mask(lv_draw_buf_t *buf, int x, int y, unsigned w, unsigned h,
                   const uint16_t *rows, uint16_t color);
void ui_meter_pc_icon(lv_draw_buf_t *buf, pc_metric_t metric, uint16_t color);
