#include "standby.h"

#include <stdio.h>
#include "pixel_font.h"
#include "widgets/primitives.h"

enum {
    FLIP_TOP = 1,
    FLIP_SEAM = 44,
    FLIP_BOTTOM = 46,
    FLIP_HALF = FLIP_SEAM - FLIP_TOP,
    FLIP_PHASE_MS = 200,
    DIGIT_X = 17,
    DIGIT_Y = 24,
    DIGIT_PITCH = 35,
    DIGIT_PIXEL = 6,
    FLAP_X = 15,
};

typedef struct {
    uint32_t started_ms;
    char from, to;
    int8_t fold; /* projected flap height: negative above hinge, positive below */
} flip_digit_t;

typedef struct {
    lv_obj_t *obj;
    flip_digit_t digits[2];
} flip_card_t;

static struct {
    lv_obj_t *date, *clock_mode;
    flip_card_t cards[2];
    bool clock_live;
} standby;

/* A shallow flap darkens more as it approaches edge-on. */
static uint32_t flap_shade(uint32_t color, int height)
{
    const uint32_t light = 3 * FLIP_HALF + height;
    const uint32_t scale = 4 * FLIP_HALF;
    return ((((color >> 11) & 31) * light / scale) << 11) |
           ((((color >> 5) & 63) * light / scale) << 5) |
           ((color & 31) * light / scale);
}

static void draw_digit_half(lv_layer_t *layer, const lv_area_t *area, int x, char digit,
                            int src_y, int dst_y, int height)
{
    unsigned id = digit == '-' ? 10u : (unsigned)(digit - '0');
    if (id > 10 || height == 0) return;
    for (int row = 0; row < 7; ++row) {
        const int start = DIGIT_Y + DIGIT_PIXEL * row;
        const int end = start + DIGIT_PIXEL;
        const int y1 = start > src_y ? start : src_y;
        const int y2 = end < src_y + FLIP_HALF ? end : src_y + FLIP_HALF;
        if (y1 >= y2) continue;
        const int y = dst_y + (y1 - src_y) * height / FLIP_HALF;
        const int h = dst_y + (y2 - src_y) * height / FLIP_HALF - y;
        if (h == 0) continue;
        const uint32_t color = row < 4 ? Color_STANDBY_DIGIT_TOP : Color_STANDBY_DIGIT_BOT;
        const uint32_t ink = flap_shade(color, height);
        for (int col = 0; col < 5; ++col) {
            if (buddy_digit_rows[id][row] & (1u << (4 - col))) {
                ui_draw_box(layer, area, x + DIGIT_PIXEL * col, y, DIGIT_PIXEL, h, ink);
            }
        }
    }
}

static void draw_clock(lv_event_t *event)
{
    const flip_card_t *card = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(card->obj, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int i = 0; i < 2; ++i) {
        const flip_digit_t *digit = &card->digits[i];
        const int x = DIGIT_X + DIGIT_PITCH * i;
        const int flap_x = FLAP_X + DIGIT_PITCH * i;
        const int fold = digit->fold;

        /* New upper half is behind the falling flap; old lower half stays below it. */
        const char upper = fold == -FLIP_HALF ? digit->from : digit->to;
        draw_digit_half(layer, &area, x, upper, FLIP_TOP, FLIP_TOP, FLIP_HALF);
        draw_digit_half(layer, &area, x, digit->from, FLIP_BOTTOM, FLIP_BOTTOM, FLIP_HALF);
        if (fold < 0 && fold != -FLIP_HALF) {
            const int y = FLIP_SEAM + fold;
            ui_draw_box(layer, &area, flap_x, y, DIGIT_PITCH, -fold,
                        flap_shade(Color_STANDBY_FLIP, -fold));
            draw_digit_half(layer, &area, x, digit->from, FLIP_TOP, y, -fold);
        } else if (fold > 0) {
            ui_draw_box(layer, &area, flap_x, FLIP_BOTTOM, DIGIT_PITCH, fold,
                        flap_shade(Color_STANDBY_FLIP_LOW, fold));
            draw_digit_half(layer, &area, x, digit->to, FLIP_BOTTOM, FLIP_BOTTOM, fold);
        }
    }
    ui_draw_box(layer, &area, 1, FLIP_SEAM, 98, FLIP_BOTTOM - FLIP_SEAM, Color_BG);
}

static void invalidate_digit(const flip_card_t *card, int i)
{
    lv_area_t area;
    lv_obj_get_coords(card->obj, &area);
    area.x1 += UI_PX(FLAP_X + DIGIT_PITCH * i);
    area.x2 = area.x1 + UI_PX(DIGIT_PITCH) - 1;
    area.y1 += UI_PX(FLIP_TOP);
    area.y2 = area.y1 + UI_PX(2 * FLIP_HALF + FLIP_BOTTOM - FLIP_SEAM) - 1;
    lv_obj_invalidate_area(card->obj, &area);
}

static void set_digit(flip_card_t *card, int i, char value, bool animate, uint32_t now)
{
    flip_digit_t *digit = &card->digits[i];
    if (!animate) {
        if (digit->from == value && digit->to == value) return;
        digit->from = digit->to = value;
        digit->fold = 0;
    } else if (digit->to != value) {
        /* A second correction during a flip starts from the nearer settled face. */
        if (digit->fold >= 0) digit->from = digit->to;
        digit->to = value;
        digit->fold = digit->from == value ? 0 : -FLIP_HALF;
        digit->started_ms = now;
    } else if (digit->from != digit->to) {
        const uint32_t elapsed = now - digit->started_ms; /* wrap-safe LVGL tick */
        if (elapsed >= 2 * FLIP_PHASE_MS) {
            digit->from = digit->to;
            digit->fold = 0;
        } else {
            /* Project the moving face, accelerating to and decelerating from edge-on. */
            const bool opening = elapsed >= FLIP_PHASE_MS;
            const uint32_t t = opening ? 2 * FLIP_PHASE_MS - elapsed : elapsed;
            const int height = FLIP_HALF - FLIP_HALF * t * t / (FLIP_PHASE_MS * FLIP_PHASE_MS);
            const int fold = opening ? height : -height;
            if (fold == digit->fold) return;
            digit->fold = fold;
        }
    } else {
        return;
    }
    invalidate_digit(card, i);
}

void ui_standby_create(lv_obj_t *page)
{
    standby.clock_live = false;
    standby.date = ui_label(page, 8, 32, 224, 16, LV_TEXT_ALIGN_CENTER, Color_STANDBY_DATE, UI_UNAVAILABLE);
    for (int i = 0; i < 2; ++i) {
        flip_card_t *card = &standby.cards[i];
        for (int d = 0; d < 2; ++d) card->digits[d] = (flip_digit_t){.from = '-', .to = '-'};
        card->obj = ui_panel(page, 10 + i * 120, 76, 100, 90);
        ui_fill_color(card->obj, Color_STANDBY_FLIP);
        ui_rect(card->obj, 1, 45, 98, 44, Color_STANDBY_FLIP_LOW);
        lv_obj_add_event_cb(card->obj, draw_clock, LV_EVENT_DRAW_POST, card);
    }
    ui_rect(page, 118, 105, 5, 5, Color_STANDBY_COLON);
    ui_rect(page, 118, 124, 5, 5, Color_STANDBY_COLON);
    ui_rect(page, 16, 184, 208, 1, Color_EDGE);
    ui_label(page, 16, 194, 120, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "今日完成");
    ui_label(page, 144, 193, 80, 16, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
    standby.clock_mode = ui_label(page, 8, 222, 224, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "等待校时");
}

void ui_standby_leave(void)
{
    /* Never animate from a stale time left on the page while it was hidden. */
    standby.clock_live = false;
}

void ui_standby_update(const char clock[6], const struct tm *time, ui_standby_clock_mode_t mode)
{
    static const char *const mode_text[] = {
        [UI_STANDBY_CLOCK_DEMO] = "模拟时钟",
        [UI_STANDBY_CLOCK_UNSET] = "等待校时",
        [UI_STANDBY_CLOCK_SYNCED] = "桥接校时",
        [UI_STANDBY_CLOCK_HOLDOVER] = "离线走时",
        [UI_STANDBY_CLOCK_ESTIMATED] = "估算时间，等待校时",
    };
    ui_text(standby.clock_mode, mode_text[time ? mode : UI_STANDBY_CLOCK_UNSET]);
    const bool animate = standby.clock_live && time != NULL;
    const uint32_t now = lv_tick_get();
    for (int i = 0; i < 2; ++i) {
        for (int d = 0; d < 2; ++d) set_digit(&standby.cards[i], d, clock[i * 3 + d], animate, now);
    }
    standby.clock_live = time != NULL;

    char date[32];
    static const char *const days[] = {"日", "一", "二", "三", "四", "五", "六"};
    if (time) {
        snprintf(date, sizeof(date), "%02d月%02d日 周%s", time->tm_mon + 1, time->tm_mday, days[time->tm_wday]);
        ui_text(standby.date, date);
    } else {
        ui_text(standby.date, UI_UNAVAILABLE);
    }
}
