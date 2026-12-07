#include "widgets/wooden_fish_card.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "fonts/pixel_font.h"
#include "widgets/primitives.h"

#define FISH_BG 0x10A3
#include "wooden_fish_art.inc"

#define FISH_EDGE 0x31A8
#define FISH_TITLE 0xC619
#define FISH_GOLD 0xFEB1
#define FLOAT_US INT64_C(450000)
#define FLOAT_HOLD_US INT64_C(108000)

enum { FLOAT_LANES = 2 };
typedef struct {
    lv_obj_t *obj;
    int64_t start_us;
    uint16_t ink;
    int y;
    bool active;
} fish_float_t;

static struct {
    lv_obj_t *box, *image, *number;
    fish_float_t floats[FLOAT_LANES];
    unsigned lane;
    int shake;
    int64_t knock_us;
    bool shaking;
    uint32_t count;
    char digits[sizeof("4294967295")];
} fish;

static void draw_bits(lv_layer_t *layer, const lv_area_t *area, int x, int y,
                      const uint8_t *rows, int w, int h, int scale, uint16_t ink)
{
    for (int row = 0; row < h; ++row) {
        for (int col = 0; col < w;) {
            if (!(rows[row] & (1U << (w - 1 - col)))) { ++col; continue; }
            const int first = col++;
            while (col < w && (rows[row] & (1U << (w - 1 - col)))) ++col;
            ui_draw_box(layer, area, x + first * scale, y + row * scale, (col - first) * scale, scale, ink);
        }
    }
}

static void draw_number(lv_event_t *event)
{
    /* Keep the full uint32 count readable without colliding with the sprite. */
    static const uint8_t mini[][5] = {
        {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
        {7,4,7,1,7}, {7,4,7,5,7}, {7,1,2,2,2}, {7,5,7,5,7}, {7,5,7,1,7},
    };
    const unsigned length = strlen(fish.digits);
    const int scale = length <= 4 ? 2 : 1;
    const int w = length <= 8 ? 5 : 3;
    const int h = length <= 8 ? 7 : 5;
    const int gap = length <= 3 ? 4 : length == 4 ? 2 : 1;
    lv_area_t area;
    lv_obj_get_coords(fish.number, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    int x = 0;
    for (const char *p = fish.digits; *p; ++p) {
        const unsigned id = (unsigned)(*p - '0');
        draw_bits(layer, &area, x, (14 - h * scale) / 2, w == 5 ? buddy_digit_rows[id] : mini[id],
                  w, h, scale, Color_INK);
        x += w * scale + gap;
    }
}

static void draw_float(lv_event_t *event)
{
    static const uint8_t plus[] = {0, 4, 4, 31, 4, 4, 0};
    const fish_float_t *f = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(f->obj, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    draw_bits(layer, &area, 0, 0, plus, 5, 7, 1, f->ink);
    draw_bits(layer, &area, 6, 0, buddy_digit_rows[1], 5, 7, 1, f->ink);
}

static uint16_t fade_to_bg(uint32_t alpha)
{
    const uint32_t inv = 255 - alpha;
    const uint32_t r = ((FISH_GOLD >> 11) * alpha + (FISH_BG >> 11) * inv + 127) / 255;
    const uint32_t g = (((FISH_GOLD >> 5) & 63U) * alpha + ((FISH_BG >> 5) & 63U) * inv + 127) / 255;
    const uint32_t b = ((FISH_GOLD & 31U) * alpha + (FISH_BG & 31U) * inv + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void settle_sprite(int shake)
{
    if (fish.shake == shake) return;
    fish.shake = shake;
    lv_obj_set_pos(fish.image, UI_PX(FISH_ART_X + shake), UI_PX(FISH_ART_Y + (shake > 0)));
}

void ui_wooden_fish_card_update(uint32_t count, bool visible, int64_t now_us)
{
    if (fish.count != count) {
        fish.count = count;
        snprintf(fish.digits, sizeof(fish.digits), "%" PRIu32, count);
        lv_obj_invalidate(fish.number);
    }
    const int64_t since_knock = now_us - fish.knock_us;
    fish.shaking = fish.shaking && visible && since_knock >= 0 && since_knock < 85000;
    settle_sprite(fish.shaking ? (since_knock < 45000 ? 1 : -1) : 0);
    for (unsigned i = 0; i < FLOAT_LANES; ++i) {
        fish_float_t *f = &fish.floats[i];
        if (!f->active) continue;
        const int64_t age = now_us - f->start_us;
        if (!visible || age < 0 || age >= FLOAT_US) {
            f->active = false;
            ui_visible(f->obj, false);
            continue;
        }
        const int64_t left = FLOAT_US - age;
        const int y = 3 + (int)((7 * left * left + FLOAT_US * FLOAT_US / 2) / (FLOAT_US * FLOAT_US));
        if (f->y != y) {
            f->y = y;
            lv_obj_set_y(f->obj, UI_PX(y));
        }
        const uint16_t ink = fade_to_bg(age <= FLOAT_HOLD_US ? 255 : (uint32_t)(left * 255 / (FLOAT_US - FLOAT_HOLD_US)));
        if (f->ink != ink) {
            f->ink = ink;
            lv_obj_invalidate(f->obj);
        }
    }
}

void ui_wooden_fish_card_knock(uint32_t count, int64_t now_us)
{
    if (now_us - fish.knock_us >= FLOAT_US) fish.lane = 0;
    fish.knock_us = now_us;
    fish.shaking = true;
    fish_float_t *f = &fish.floats[fish.lane];
    fish.lane = (fish.lane + 1) % FLOAT_LANES;
    f->start_us = now_us;
    f->active = true;
    ui_visible(f->obj, true);
    ui_wooden_fish_card_update(count, true, now_us);
}

bool ui_wooden_fish_card_hit(const lv_point_t *point)
{
    lv_area_t area;
    lv_obj_get_coords(fish.box, &area);
    /* Stable target with padding: shake never moves the touch area. */
    return point->x >= area.x1 + UI_PX(FISH_ART_X - 3) && point->x < area.x1 + UI_PX(FISH_ART_X + FISH_ART_W + 3) &&
           point->y >= area.y1 + UI_PX(FISH_ART_Y - 4) && point->y < area.y1 + UI_PX(FISH_ART_Y + FISH_ART_H + 4);
}

void ui_wooden_fish_card_create(lv_obj_t *parent)
{
    memset(&fish, 0, sizeof(fish));
    fish.box = ui_rect(parent, 0, 0, 108, 56, FISH_BG);
    /* Keep LVGL's border-width inset from shifting the artwork or hit area. */
    lv_obj_t *frame = ui_rect(fish.box, 0, 0, 108, 56, FISH_BG);
    lv_obj_set_style_bg_opa(frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(frame, UI_PX(1), 0);
    ui_border_color(frame, FISH_EDGE);
    ui_label(fish.box, 9, 11, 48, 12, LV_TEXT_ALIGN_LEFT, FISH_TITLE, "今日功德");

    fish.number = ui_rect(fish.box, 9, 28, 48, 14, FISH_BG);
    lv_obj_set_style_bg_opa(fish.number, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(fish.number, draw_number, LV_EVENT_DRAW_MAIN, NULL);
    fish.digits[0] = '0';

    fish.image = lv_image_create(fish.box);
    lv_obj_set_clickable(fish.image, false);
    lv_image_set_src(fish.image, &wooden_fish_image);
    lv_obj_set_pos(fish.image, UI_PX(FISH_ART_X), UI_PX(FISH_ART_Y));

    for (unsigned i = 0; i < FLOAT_LANES; ++i) {
        fish_float_t *f = &fish.floats[i];
        f->y = 10;
        f->obj = ui_rect(fish.box, i == 0 ? 91 : 60, f->y, 11, 7, FISH_BG);
        lv_obj_set_style_bg_opa(f->obj, LV_OPA_TRANSP, 0);
        lv_obj_add_event_cb(f->obj, draw_float, LV_EVENT_DRAW_MAIN, f);
        ui_visible(f->obj, false);
    }
}
