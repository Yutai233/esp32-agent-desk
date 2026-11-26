#pragma once

#include "dsh_model.h"
#include "ui_theme.h"

typedef enum { UI_METRIC_BALANCE, UI_METRIC_TOKENS } ui_metric_kind_t;

typedef struct {
    lv_obj_t *title, *value, *range, *plot;
    ui_metric_kind_t kind;
    bool compact;
    uint8_t plot_w, plot_h, count_or_mask;
    uint8_t heights[DS_BALANCE_HISTORY_MAX];
} ui_metric_card_t;

/* Compact cards fill a 108×56 home slot; wide cards preserve the details layout. */
void ui_metric_card_create(lv_obj_t *parent, int x, int y, ui_metric_card_t *card,
                           ui_metric_kind_t kind, bool compact);
void ui_metric_card_update(ui_metric_card_t *card, const ds_metrics_t *metrics, bool cached);
