#pragma once

#include "device.h"
#include "lvgl.h"

typedef void (*ui_prefs_changed_cb_t)(buddy_prefs_t prefs);
typedef void (*ui_light_preview_cb_t)(uint8_t percent);

void ui_settings_create(lv_obj_t *page, ui_prefs_changed_cb_t on_change,
                        ui_light_preview_cb_t on_light_preview, bool demo);
void ui_settings_show_power(void);
void ui_settings_show_connection(void);
void ui_settings_leave(void);
void ui_settings_update(buddy_prefs_t prefs, buddy_power_t power, unsigned active_degrees, int64_t now_us);
