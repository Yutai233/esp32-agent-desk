#pragma once

#include "bridge_connection.h"
#include "lvgl.h"

void ui_connection_create(lv_obj_t *view, bool demo);
void ui_connection_update(int64_t now_us);
void ui_connection_hide(void);
