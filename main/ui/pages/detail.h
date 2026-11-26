#pragma once

#include "ds_view.h"

void ui_detail_create(lv_obj_t *page, bool demo);
void ui_detail_update(const ui_ds_content_t *content, buddy_power_t power,
                      const dsh_model_t *model, ds_validity_t validity);
void ui_detail_leave(void);
