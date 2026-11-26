#pragma once

#include "device.h"
#include "headset_model.h"
#include "lvgl.h"
#include "pc_history.h"

void ui_devices_create(lv_obj_t *page, bool demo);
void ui_devices_update(buddy_power_t power, pc_readings_t pc, pc_thermal_t thermal,
                       const pc_history_t *history, headset_status_t headset, int64_t now_us);
