#pragma once

#include "headset_model.h"
#include "ui_theme.h"

uint16_t ui_headset_battery_color(int battery);
void ui_headset_card_create(lv_obj_t *parent, int x, int y);
void ui_headset_card_update(headset_status_t status, int64_t now_us);
