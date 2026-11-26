#include "devices.h"

#include <stdio.h>
#include <string.h>
#include "pixel_font.h"
#include "widgets/header.h"
#include "widgets/headset_card.h"
#include "widgets/pc_card.h"
#include "widgets/primitives.h"

enum {
    BODY_W = 224, BODY_H = 240 - UI_HEADER_H - UI_SCROLL_HINT_H, CARD_W = 222, CARD_H = 52, CARD_STEP = 57,
    PLOT_X = 33, PLOT_Y = 22, PLOT_W = 180, PLOT_H = 25,
    AXIS_Y = 6 + PC_METRIC_COUNT * CARD_STEP,
    HEADSET_Y = AXIS_Y + 19, HEADSET_H = 50, BATTERY_W = 204,
    ROW_MASK = 0x7f, ROW_BREAK = 0x80,
};

static const char *const metric_titles[PC_METRIC_COUNT] = {
    [PC_TEMP] = "GPU 温度", [PC_CPU] = "CPU 占用", [PC_RAM] = "内存占用",
};

typedef struct {
    lv_obj_t *value, *plot;
    uint8_t rows[PC_HISTORY_SLOTS]; /* Zero means missing; high bit breaks a join. */
} trend_t;

static struct {
    ui_ds_header_t header;
    ui_scroll_hint_t scroll_hint;
    lv_obj_t *body, *headset_state, *headset_value, *battery_fill;
    trend_t trends[PC_METRIC_COUNT];
    int64_t plotted_bucket;
    uint32_t plotted_revision;
} view;

static void draw_trend(lv_event_t *event)
{
    const trend_t *chart = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    ui_draw_box(layer, &area, 0, PLOT_H - 1, PLOT_W, 1, Color_EDGE);
    ui_draw_box(layer, &area, 0, 0, PLOT_W, 1, Color_EDGE);
    unsigned i = 0;
    int previous_y = 0;
    while (i < PC_HISTORY_SLOTS) {
        const uint8_t row = chart->rows[i];
        const int y = row & ROW_MASK;
        if (!y) {
            previous_y = 0;
            ++i;
            continue;
        }
        const int left = (int)i * PLOT_W / PC_HISTORY_SLOTS;
        const bool join = previous_y && !(row & ROW_BREAK);
        /* Leave an actual blank column for a null/recovery within one slot. */
        const int start = left + (previous_y && !join);
        do { ++i; } while (i < PC_HISTORY_SLOTS && chart->rows[i] == y);
        const int right = (int)i * PLOT_W / PC_HISTORY_SLOTS;
        ui_draw_box(layer, &area, start, y, right - start, PLOT_H - 1 - y, Color_TREND_FILL);
        ui_draw_box(layer, &area, start, y, right - start, 1, Color_TREND_LINE);
        if (join && previous_y != y) {
            const int top = y < previous_y ? y : previous_y;
            const int bottom = y > previous_y ? y : previous_y;
            ui_draw_box(layer, &area, left, top, 1, bottom - top + 1, Color_TREND_LINE);
        }
        previous_y = y;
    }
}

static lv_obj_t *reading_label(lv_obj_t *card)
{
    lv_obj_t *label = ui_label(card, 106, 1, 107, 16, LV_TEXT_ALIGN_RIGHT, Color_MUTED, UI_UNAVAILABLE);
    lv_obj_set_style_text_font(label, &buddy_pixel_40, 0);
    return label;
}

static void create_trend(pc_metric_t metric)
{
    trend_t *chart = &view.trends[metric];
    lv_obj_t *card = ui_panel(view.body, 0, 6 + metric * CARD_STEP, CARD_W, CARD_H);
    ui_label(card, 8, 6, 92, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, metric_titles[metric]);
    chart->value = reading_label(card);
    ui_label(card, 8, PLOT_Y - 3, 21, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "100");
    ui_label(card, 8, PLOT_Y + PLOT_H - 11, 21, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED,
             metric == PC_TEMP ? "30" : "0");
    chart->plot = ui_rect(card, PLOT_X, PLOT_Y, PLOT_W, PLOT_H, Color_CARD);
    lv_obj_add_event_cb(chart->plot, draw_trend, LV_EVENT_DRAW_MAIN_END, chart);
}

void ui_devices_create(lv_obj_t *page, bool demo)
{
    memset(&view, 0, sizeof(view));
    view.plotted_bucket = -1;
    ui_ds_header_create(page, &view.header, UI_PAGE_DEVICES);
    view.body = ui_rect(page, 8, UI_HEADER_H, BODY_W, BODY_H, Color_BG);
    lv_obj_set_scrollable(view.body, true);
    lv_obj_set_clickable(view.body, true);
    lv_obj_set_scroll_dir(view.body, LV_DIR_VER);
    lv_obj_set_scroll_elastic(view.body, false);
    lv_obj_set_scrollbar_mode(view.body, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(view.body, UI_PX(1), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(view.body, UI_PX(2), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(view.body, ui_color(Color_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(view.body, LV_OPA_50, LV_PART_SCROLLBAR);
    for (pc_metric_t metric = PC_TEMP; metric < PC_METRIC_COUNT; ++metric) create_trend(metric);
    ui_label(view.body, 41, AXIS_Y, 100, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "5 分钟前");
    ui_label(view.body, 150, AXIS_Y, 71, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "现在");

    lv_obj_t *headset = ui_panel(view.body, 0, HEADSET_Y, CARD_W, HEADSET_H);
    ui_label(headset, 8, 7, 94, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "蓝牙耳机");
    view.headset_state = ui_label(headset, 8, 23, 94, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "状态未知");
    view.headset_value = reading_label(headset);
    lv_obj_set_y(view.headset_value, UI_PX(12));
    lv_obj_t *track = ui_rect(headset, 8, 38, BATTERY_W, 4, Color_EDGE);
    view.battery_fill = ui_rect(track, 0, 0, BATTERY_W, 4, Color_EDGE);
    ui_visible(view.battery_fill, false);
    ui_rect(view.body, 0, HEADSET_Y + HEADSET_H, CARD_W, 8, Color_BG);

    ui_scroll_hint_create(&view.scroll_hint, page, UI_HEADER_H + BODY_H);
    if (demo) ui_label(page, 170, UI_HEADER_H + BODY_H, 60, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "演示数据");
}

static unsigned plot_row(pc_metric_t metric, int value)
{
    const int low = metric == PC_TEMP ? 30 : 0;
    if (value < low) value = low;
    if (value > 100) value = 100;
    return PLOT_H - 2 - (value - low) * (PLOT_H - 3) / (100 - low);
}

static void update_trends(const pc_history_t *history, int64_t now_us)
{
    const int64_t bucket = now_us / PC_HISTORY_STEP_US;
    if (view.plotted_bucket == bucket && view.plotted_revision == history->revision) return;
    view.plotted_bucket = bucket;
    view.plotted_revision = history->revision;
    uint8_t rows[PC_METRIC_COUNT][PC_HISTORY_SLOTS] = {{0}};
    for (unsigned i = 0; i < PC_HISTORY_SLOTS; ++i) {
        const pc_history_sample_t sample = pc_history_read(history, bucket - (PC_HISTORY_SLOTS - 1) + i);
        for (pc_metric_t metric = PC_TEMP; metric < PC_METRIC_COUNT; ++metric) {
            const unsigned bit = PC_METRIC_BIT(metric);
            if (!(sample.readings.valid & bit)) continue;
            rows[metric][i] = (uint8_t)(plot_row(metric, sample.readings.value[metric]) |
                                       (sample.break_before & bit ? ROW_BREAK : 0));
        }
    }
    for (pc_metric_t metric = PC_TEMP; metric < PC_METRIC_COUNT; ++metric) {
        trend_t *chart = &view.trends[metric];
        if (!memcmp(chart->rows, rows[metric], sizeof(chart->rows))) continue;
        memcpy(chart->rows, rows[metric], sizeof(chart->rows));
        lv_obj_invalidate(chart->plot);
    }
}

static void update_headset(headset_status_t headset)
{
    const bool connected = headset.connection == HEADSET_CONNECTED;
    const int battery = connected ? headset.battery_pct : HEADSET_UNKNOWN_VALUE;
    ui_text(view.headset_state, connected ? "已连接" :
            headset.connection == HEADSET_DISCONNECTED ? "未连接" : "状态未知");
    ui_text_color(view.headset_state, connected ? ui_headset_battery_color(100) : Color_MUTED);
    if (battery < 0) ui_text(view.headset_value, UI_UNAVAILABLE);
    else {
        char text[12];
        snprintf(text, sizeof(text), "%d%%", battery);
        ui_text(view.headset_value, text);
    }
    ui_text_color(view.headset_value, ui_headset_battery_color(battery));
    if (battery > 0) {
        const int width = UI_PX(BATTERY_W * battery / 100);
        if (lv_obj_get_style_width(view.battery_fill, 0) != width) lv_obj_set_width(view.battery_fill, width);
        ui_fill_color(view.battery_fill, ui_headset_battery_color(battery));
    }
    ui_visible(view.battery_fill, battery > 0);
}

void ui_devices_update(buddy_power_t power, pc_readings_t pc, pc_thermal_t thermal,
                       const pc_history_t *history, headset_status_t headset, int64_t now_us)
{
    ui_ds_header_update(&view.header, power);
    for (pc_metric_t metric = PC_TEMP; metric < PC_METRIC_COUNT; ++metric) {
        lv_obj_t *value = view.trends[metric].value;
        if (!(pc.valid & PC_METRIC_BIT(metric))) {
            ui_text(value, UI_UNAVAILABLE);
            ui_text_color(value, Color_MUTED);
            continue;
        }
        char text[16];
        snprintf(text, sizeof(text), metric == PC_TEMP ? "%d°C" : "%d%%", pc.value[metric]);
        ui_text(value, text);
        ui_text_color(value, ui_pc_metric_color(metric, thermal));
    }
    update_trends(history, now_us);
    update_headset(headset);
    ui_scroll_hint_update(&view.scroll_hint, view.body, now_us);
}
