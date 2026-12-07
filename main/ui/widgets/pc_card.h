#pragma once

#include "lvgl.h"
#include "pc_model.h"

uint16_t ui_pc_metric_color(pc_metric_t metric, pc_thermal_t thermal);
void ui_pc_card_create(lv_obj_t *parent, int x, int y);
bool ui_pc_card_swipe(const lv_point_t *origin, lv_dir_t dir);
void ui_pc_card_set_page(unsigned page);
void ui_pc_card_show_pager(bool show);
void ui_pc_card_update(pc_readings_t readings, pc_thermal_t thermal);
