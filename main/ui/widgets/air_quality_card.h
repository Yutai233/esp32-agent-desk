#pragma once

#include "air_quality.h"
#include "ui_theme.h"

void ui_air_quality_card_create(lv_obj_t *parent, int x, int y);
void ui_air_quality_card_update(const air_quality_t *data, bool fresh);
bool ui_air_quality_card_swipe(const lv_point_t *origin, lv_dir_t dir);
void ui_air_quality_card_set_page(unsigned page);
void ui_air_quality_card_show_pager(bool show);
