#include "widgets/pixel_meter.h"

#include <stdio.h>
#include "fonts/pixel_font.h"

typedef struct { uint8_t x, y; uint16_t permille; } ring_pixel_t;
#include "pc_card_art.inc"

static void put(lv_draw_buf_t *buf, unsigned x, unsigned y, uint16_t color)
{
    if (x >= UI_METER_W || y >= UI_METER_H) return;
    uint8_t *px = buf->data + UI_PX(y) * buf->header.stride + UI_PX(x) * 2;
    for (unsigned dy = 0; dy < UI_PX(1); ++dy, px += buf->header.stride) {
        for (unsigned dx = 0; dx < UI_PX(1); ++dx) {
            px[2 * dx] = (uint8_t)color;
            px[2 * dx + 1] = (uint8_t)(color >> 8);
        }
    }
}

void ui_meter_mask(lv_draw_buf_t *buf, int x, int y, unsigned w, unsigned h,
                      const uint16_t *rows, uint16_t color)
{
    for (unsigned dy = 0; dy < h; ++dy) {
        for (unsigned dx = 0; dx < w; ++dx) {
            if (rows[dy] & (1u << (w - 1 - dx))) put(buf, x + (int)dx, y + (int)dy, color);
        }
    }
}

void ui_meter_base(lv_draw_buf_t *buf, unsigned permille, uint16_t accent)
{
    for (unsigned y = 0; y < UI_METER_H; ++y) {
        for (unsigned x = 0; x < UI_METER_W; ++x) put(buf, x, y, Color_CARD);
    }
    for (unsigned i = 0; i < sizeof(ring_pixels) / sizeof(*ring_pixels); ++i) {
        const ring_pixel_t *p = &ring_pixels[i];
        put(buf, p->x, p->y, p->permille <= permille ? accent : Color_EDGE);
    }
}

void ui_meter_reading(lv_draw_buf_t *buf, int value, bool valid, bool percent, int unit_width_limit)
{
    const int number_y = 11;
    if (!valid) {
        static const uint16_t dash[] = {0xFFF, 0xFFF};
        ui_meter_mask(buf, (UI_METER_W - 12) / 2, 17, 12, 2, dash, Color_MUTED);
        return;
    }
    char text[sizeof("-32768")];
    const int length = snprintf(text, sizeof(text), "%d", value);
    const int gap = length >= 3 ? 1 : 2;
    int width = -gap;
    for (const char *p = text; *p; ++p) {
        width += (*p == '1' || *p == '-' ? 6 : 10) + gap;
    }
    /* On the widest readings, leave the icon to identify the metric. */
    const bool show_unit = width + 4 <= unit_width_limit;
    int x = UI_METER_W / 2 - (width + (show_unit ? 4 : 0)) / 2;
    for (const char *p = text; *p; ++p) {
        const unsigned id = *p == '-' ? 10 : *p - '0';
        const bool trim = *p == '1' || *p == '-';
        const unsigned cols = trim ? 3 : 5;
        for (unsigned row = 0; row < 7; ++row) {
            for (unsigned col = 0; col < cols; ++col) {
                if (!(buddy_digit_rows[id][row] & (1u << ((trim ? 3 : 4) - col)))) continue;
                for (unsigned dy = 0; dy < 2; ++dy) {
                    for (unsigned dx = 0; dx < 2; ++dx) {
                        put(buf, x + 2 * col + dx, number_y + 2 * row + dy, Color_INK);
                    }
                }
            }
        }
        x += (int)cols * 2 + gap;
    }
    if (show_unit) {
        ui_meter_mask(buf, x - gap + 1, percent ? 20 : number_y, 3, percent ? 5 : 3,
                  unit_rows[percent], Color_MUTED);
    }
}

void ui_meter_aqi_reading(lv_draw_buf_t *buf, int aqi)
{
    if (aqi < 100) {
        ui_meter_reading(buf, aqi, aqi >= 0, false, 0);
        return;
    }
    /* Three digits need a smaller 8×12 raster to keep clear of the ring. */
    const int digits[] = {aqi / 100, aqi / 10 % 10, aqi % 10};
    for (unsigned digit = 0; digit < 3; ++digit) {
        for (unsigned row = 0; row < 12; ++row) {
            const unsigned bits = buddy_digit_rows[digits[digit]][(row * 7 + 3) / 12];
            for (unsigned col = 0; col < 8; ++col) {
                if (bits & (1u << (4 - (col * 5 + 2) / 8))) {
                    put(buf, 7 + 9 * digit + col, 12 + row, Color_INK);
                }
            }
        }
    }
}

void ui_meter_pc_icon(lv_draw_buf_t *buf, pc_metric_t metric, uint16_t color)
{
    ui_meter_mask(buf, 12, 26, 16, 16, icon_rows[metric], color);
}
