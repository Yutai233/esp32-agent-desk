#include "detail.h"

#include <stdio.h>
#include "ui_clock.h"
#include "widgets/detail_metrics.h"
#include "widgets/primitives.h"

static struct {
    ui_ds_header_t header;
    ui_ds_status_t status;
    ui_ds_toast_t toast;
    ui_metric_card_t balance, tokens;
    lv_obj_t *summary, *task_title, *task, *link, *updated;
} detail;

void ui_detail_create(lv_obj_t *page, bool demo)
{
    ui_ds_header_create(page, &detail.header, UI_PAGE_DETAIL);
    detail.summary = ui_panel(page, 8, 42, 224, 42);
    detail.status = ui_ds_status_create(detail.summary, 8, 4, 206);
    detail.task_title = ui_label(detail.summary, 8, 22, 62, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "当前任务");
    detail.task = ui_label(detail.summary, 72, 22, 144, 12, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
    ui_metric_card_create(page, 8, 92, &detail.balance, UI_METRIC_BALANCE, false);
    ui_metric_card_create(page, 8, 152, &detail.tokens, UI_METRIC_TOKENS, false);
    detail.link = ui_label(page, 8, 218, 115, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");
    detail.updated = demo ? NULL : ui_label(page, 123, 218, 109, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, UI_UNAVAILABLE);
    if (demo) ui_label(page, 123, 218, 109, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "演示数据");
    detail.toast = ui_ds_toast_create(page);
}

void ui_detail_update(const ui_ds_content_t *content, buddy_power_t power,
                      const dsh_model_t *model, ds_validity_t validity)
{
    const bool cached = model->has_snapshot && validity != DS_FRESH;
    ui_ds_header_update(&detail.header, power);
    if (cached) {
        char title[48];
        snprintf(title, sizeof(title), "上次状态：%s", ui_ds_status_title(model->state, model->phase));
        ui_ds_content_t previous = *content;
        previous.title = title;
        previous.color = Color_MUTED;
        ui_ds_status_update(&detail.status, &previous);
    } else {
        ui_ds_status_update(&detail.status, content);
    }
    ui_border_color(detail.summary, validity == DS_FRESH ? content->border : Color_EDGE);
    const char *task = model->has_snapshot ? dsh_model_task_label(model->label) : NULL;
    ui_text(detail.task_title, cached ? "最近任务" : "当前任务");
    ui_text(detail.task, task ? task : UI_UNAVAILABLE);
    ui_metric_card_update(&detail.balance, &model->metrics, cached);
    ui_metric_card_update(&detail.tokens, &model->metrics, cached);
    ui_text(detail.link, content->link);
    if (detail.updated) {
        char update[32], time[6];
        struct tm t;
        if (model->has_state_time && ui_decode_local_seconds(model->state_local_s, &t)) {
            ui_format_clock(time, &t);
            snprintf(update, sizeof(update), "%02d-%02d %s 同步", t.tm_mon + 1, t.tm_mday, time);
            ui_text(detail.updated, update);
        } else {
            ui_text(detail.updated, UI_UNAVAILABLE);
        }
    }
    ui_ds_toast_update(&detail.toast, content);
}

void ui_detail_leave(void)
{
    ui_ds_toast_hide(&detail.toast);
}
