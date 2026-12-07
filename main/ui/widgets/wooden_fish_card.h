#pragma once

#include "ui_theme.h"

void ui_wooden_fish_card_create(lv_obj_t *parent);
bool ui_wooden_fish_card_hit(const lv_point_t *point);
void ui_wooden_fish_card_knock(uint32_t count, int64_t now_us);
void ui_wooden_fish_card_update(uint32_t count, bool visible, int64_t now_us);
