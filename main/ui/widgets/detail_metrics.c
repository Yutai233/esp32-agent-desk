#include "detail_metrics.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "ds_view.h"
#include "pixel_font.h"
#include "widgets/primitives.h"

#define Color_PLOT_BASE 0x4A4B   /* #4b4a59 */
#define Color_TOKEN_BAR 0x83FF   /* #827cff */

static void compact_tokens(char out[16], uint64_t tokens)
{
    static const char suffix[] = " KMBTP";
    uint64_t scale = 1;
    unsigned unit = 0;
    while (unit < sizeof(suffix) - 2 && tokens >= scale * 1000) {
        scale *= 1000;
        ++unit;
    }
    if (!unit) {
        snprintf(out, 16, "%" PRIu64, tokens);
        return;
    }
    uint64_t tenths = (tokens * 10 + scale / 2) / scale;
    if (tenths >= 10000 && unit < sizeof(suffix) - 2) {
        ++unit;
        tenths = 10;
    }
    if (tenths % 10) snprintf(out, 16, "%" PRIu64 ".%u%c", tenths / 10, (unsigned)(tenths % 10), suffix[unit]);
    else snprintf(out, 16, "%" PRIu64 "%c", tenths / 10, suffix[unit]);
}

static void draw_plot(lv_event_t *event)
{
    const ui_metric_card_t *card = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    const int w = card->plot_w, h = card->plot_h;
    if (card->kind == UI_METRIC_TOKENS) {
        ui_draw_box(layer, &area, 0, h - 1, w, 1, Color_PLOT_BASE);
        const int stride = (w - 2) / DS_TOKEN_HISTORY_DAYS;
        for (unsigned i = 0; i < DS_TOKEN_HISTORY_DAYS; ++i) {
            if (!(card->count_or_mask & (1U << i))) continue;
            const int height = card->heights[i];
            const bool today = i == DS_TOKEN_HISTORY_DAYS - 1;
            ui_draw_box(layer, &area, 1 + (int)i * stride, h - 1 - height, stride - 3, height,
                        today ? Color_ACCENT : Color_TOKEN_BAR);
        }
        return;
    }
    const unsigned count = card->count_or_mask;
    if (count < 2) {
        ui_draw_box(layer, &area, 0, h - 1, w, 1, Color_EDGE);
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        const int left = (int)i * w / (int)count;
        const int right = (int)(i + 1) * w / (int)count;
        const int y = h - card->heights[i];
        ui_draw_box(layer, &area, left, y, right - left, h - y, Color_TREND_FILL);
        ui_draw_box(layer, &area, left, y, right - left, 1, Color_TREND_LINE);
        if (i) {
            const int previous = h - card->heights[i - 1];
            const int top = y < previous ? y : previous;
            const int distance = y < previous ? previous - y : y - previous;
            if (distance) ui_draw_box(layer, &area, left, top, 1, distance + 1, Color_TREND_LINE);
        }
    }
}

static void create_plot(lv_obj_t *parent, ui_metric_card_t *card, int x, int y, uint8_t w, uint8_t h)
{
    card->plot_w = w;
    card->plot_h = h;
    card->plot = ui_rect(parent, x, y, w, h, Color_CARD);
    lv_obj_set_style_bg_opa(card->plot, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(card->plot, draw_plot, LV_EVENT_DRAW_MAIN, card);
}

void ui_metric_card_create(lv_obj_t *parent, int x, int y, ui_metric_card_t *card,
                           ui_metric_kind_t kind, bool compact)
{
    *card = (ui_metric_card_t){.kind = kind, .compact = compact};
    const bool balance = kind == UI_METRIC_BALANCE;
    lv_obj_t *box;
    if (compact) {
        box = ui_rect(parent, x, y, 108, 56, Color_CARD);
        lv_obj_set_style_border_width(box, UI_PX(1), 0);
        lv_obj_set_style_border_post(box, true, 0);
        ui_border_color(box, Color_EDGE);
        card->title = ui_label(box, 7, 5, 94, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED,
                               balance ? "用户余额" : "今日 Token");
        card->value = ui_label(box, 7, 17, 94, 16, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
        if (!balance) card->range = ui_label(box, 7, 39, 39, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "7 日");
        create_plot(box, card, balance ? 7 : 46, 39, balance ? 94 : 55, 11);
    } else if (balance) {
        box = ui_panel(parent, x, y, 224, 52);
        card->title = ui_label(box, 8, 9, 76, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "账户余额");
        card->value = ui_label(box, 63, 5, 152, 16, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
        create_plot(box, card, 9, 28, 206, 17);
    } else {
        box = ui_panel(parent, x, y, 224, 61);
        card->title = ui_label(box, 8, 10, 96, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "今日 Token");
        card->value = ui_label(box, 105, 5, 110, 16, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
        card->range = ui_label(box, 8, 38, 114, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "近 7 日");
        create_plot(box, card, 129, 31, 86, 20);
    }
    lv_obj_set_style_text_font(card->value, &buddy_pixel_40, 0);
}

static uint8_t balance_heights(const ds_metrics_t *metrics, int h, uint8_t *heights)
{
    const uint8_t count = metrics->balance_history_count;
    if (count < 2 || count > DS_BALANCE_HISTORY_MAX) return 0;
    int64_t low = metrics->balance_history[0], high = low;
    for (unsigned i = 1; i < count; ++i) {
        const int64_t n = metrics->balance_history[i];
        if (n < low) low = n;
        if (n > high) high = n;
    }
    for (unsigned i = 0; i < count; ++i) {
        const int64_t n = metrics->balance_history[i];
        heights[i] = (uint8_t)(low == high ? h / 2 : 2 + (n - low) * (h - 3) / (high - low));
    }
    return count;
}

static uint8_t token_heights(const ds_metrics_t *metrics, int h, uint8_t *heights)
{
    uint8_t mask = metrics->token_history_mask;
    const bool today_only = !mask && metrics->has_tokens;
    if (today_only) mask = 1U << (DS_TOKEN_HISTORY_DAYS - 1);
    uint64_t peak = 0;
    for (unsigned i = 0; i < DS_TOKEN_HISTORY_DAYS; ++i) {
        if (!(mask & (1U << i))) continue;
        const uint64_t n = (uint64_t)(today_only ? metrics->tokens : metrics->token_history[i]);
        if (n > peak) peak = n;
    }
    for (unsigned i = 0; i < DS_TOKEN_HISTORY_DAYS; ++i) {
        if (!(mask & (1U << i))) continue;
        const uint64_t n = (uint64_t)(today_only ? metrics->tokens : metrics->token_history[i]);
        /* Known zero gets a one-pixel tick; absent days remain blank. */
        heights[i] = (uint8_t)(n == 0 ? 1 : 2 + ((h - 3) * n) / peak);
    }
    return mask;
}

void ui_metric_card_update(ui_metric_card_t *card, const ds_metrics_t *metrics, bool cached)
{
    uint8_t heights[DS_BALANCE_HISTORY_MAX] = {0};
    uint8_t count_or_mask;
    char text[40] = UI_UNAVAILABLE;
    if (card->kind == UI_METRIC_BALANCE) {
        const bool known = metrics->currency == 1 || metrics->currency == 2;
        const int64_t minor = metrics->balance_minor;
        if (known) {
            const uint64_t mag = minor < 0 ? (uint64_t)(-(minor + 1)) + 1U : (uint64_t)minor;
            snprintf(text, sizeof(text), "%s%s%" PRIu64 ".%02" PRIu64,
                     minor < 0 ? "-" : "", metrics->currency == 1 ? "¥" : "$", mag / 100, mag % 100);
        }
        if (card->compact) ui_text(card->title, cached && known ? "上次余额" : "用户余额");
        ui_text_color(card->value, !known ? Color_INK : minor < 0 ? Color_DS_ERROR : Color_DS_DONE);
        count_or_mask = known ? balance_heights(metrics, card->plot_h, heights) : 0;
    } else {
        ui_text(card->title, cached ? "同步日 Token" : "今日 Token");
        if (!card->compact) ui_text(card->range, cached ? "同步时近 7 日" : "近 7 日");
        if (metrics->has_tokens) compact_tokens(text, (uint64_t)metrics->tokens);
        count_or_mask = token_heights(metrics, card->plot_h, heights);
    }
    if (card->compact && strcmp(lv_label_get_text(card->value), text)) {
        /* Half-width numeric glyphs; use smaller type rather than clip long balances. */
        lv_point_t size;
        lv_text_get_size(&size, text, &buddy_pixel_40, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        const lv_font_t *font = &buddy_pixel_40;
        if (size.x > UI_PX(94)) {
            lv_text_get_size(&size, text, &buddy_pixel_32, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            font = size.x <= UI_PX(94) ? &buddy_pixel_32 : &buddy_pixel_24;
        }
        if (lv_obj_get_style_text_font(card->value, 0) != font) lv_obj_set_style_text_font(card->value, font, 0);
        lv_obj_set_y(card->value, UI_PX(27) - font->line_height / 2);
    }
    ui_text(card->value, text);
    if (card->count_or_mask != count_or_mask || memcmp(card->heights, heights, sizeof(heights))) {
        card->count_or_mask = count_or_mask;
        memcpy(card->heights, heights, sizeof(heights));
        lv_obj_invalidate(card->plot);
    }
}
