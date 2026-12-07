#include "widgets/pc_card.h"

#include <string.h>
#include "widgets/pixel_meter.h"
#include "widgets/primitives.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

#define CARD_W 108
#define CARD_H 56
#define METER_Y 8
#define Color_PC_TEMP_NORMAL 0x3EF0 /* #3DDC84 */
#define Color_PC_TEMP_WARM 0xF524   /* #F5A524 */
#define Color_PC_TEMP_HOT 0xFA8A    /* #FF5050 */
#define Color_PC_RAM 0x8DFF         /* #8BBFFF */

static struct {
    lv_obj_t *box, *canvas[2], *pager[2];
    pc_readings_t latest;
    pc_thermal_t thermal;
    lv_draw_buf_t buf[2];
    int16_t shown_value[2];
    uint16_t shown_accent[2];
    uint8_t shown_metric[2];
    bool shown_valid[2];
    unsigned page;
} card;

static unsigned ring_fill(pc_metric_t metric, int value)
{
    const int low = metric == PC_TEMP ? 30 : 0;
    const int range = 100 - low;
    if (value <= low) return 0;
    if (value >= 100) return 1000;
    /* Rasterize only the ring in 5% steps; leave the number unrounded. */
    return (unsigned)((20 * (value - low) + range / 2) / range) * 50;
}

uint16_t ui_pc_metric_color(pc_metric_t metric, pc_thermal_t thermal)
{
    if (metric == PC_CPU) return Color_ACCENT;
    if (metric == PC_RAM) return Color_PC_RAM;
    switch (thermal) {
        case PC_THERMAL_NORMAL: return Color_PC_TEMP_NORMAL;
        case PC_THERMAL_WARM: return Color_PC_TEMP_WARM;
        case PC_THERMAL_HOT: return Color_PC_TEMP_HOT;
        default: return Color_MUTED;
    }
}

static void update_meter(unsigned slot, pc_metric_t metric)
{
    if (!card.canvas[slot]) return;
    const bool valid = (card.latest.valid & PC_METRIC_BIT(metric)) != 0;
    const int value = valid ? card.latest.value[metric] : 0;
    const uint16_t accent = valid ? ui_pc_metric_color(metric, card.thermal) : Color_MUTED;
    if (card.shown_metric[slot] == metric && card.shown_valid[slot] == valid &&
        card.shown_value[slot] == value && card.shown_accent[slot] == accent) return;
    card.shown_metric[slot] = metric;
    card.shown_valid[slot] = valid;
    card.shown_value[slot] = value;
    card.shown_accent[slot] = accent;
    lv_draw_buf_t *buf = &card.buf[slot];
    ui_meter_base(buf, valid ? ring_fill(metric, value) : 0, accent);
    ui_meter_reading(buf, value, valid, metric != PC_TEMP, 30);
    ui_meter_pc_icon(buf, metric, accent);
    lv_draw_buf_flush_cache(buf, NULL);
    lv_obj_invalidate(card.canvas[slot]);
}

void ui_pc_card_update(pc_readings_t readings, pc_thermal_t thermal)
{
    card.latest = readings;
    card.thermal = thermal;
    update_meter(0, card.page == 0 ? PC_TEMP : PC_CPU);
    update_meter(1, card.page == 0 ? PC_CPU : PC_RAM);
}

void ui_pc_card_set_page(unsigned page)
{
    if (page > 1 || page == card.page) return;
    card.page = page;
    ui_fill_color(card.pager[0], page == 0 ? Color_ACCENT : Color_EDGE);
    ui_fill_color(card.pager[1], page == 1 ? Color_ACCENT : Color_EDGE);
    ui_pc_card_update(card.latest, card.thermal);
}

void ui_pc_card_show_pager(bool show)
{
    for (unsigned i = 0; i < 2; ++i) ui_visible(card.pager[i], show);
}

bool ui_pc_card_swipe(const lv_point_t *origin, lv_dir_t dir)
{
    lv_area_t rect;
    lv_obj_get_coords(card.box, &rect);
    if (origin->x < rect.x1 || origin->x > rect.x2 || origin->y < rect.y1 || origin->y > rect.y2) return false;
    ui_pc_card_set_page(dir == LV_DIR_LEFT ? 1u : 0u);
    return true; /* Even an outward swipe at an end belongs to the card. */
}

static void create_meter(unsigned slot)
{
#ifdef ESP_PLATFORM
    /* Source image only: keep LCD DMA and other internal allocations separate. */
    void *data = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, UI_METER_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        ESP_LOGE("pc_card", "Could not allocate the PSRAM meter");
        return;
    }
#else
    static LV_ATTRIBUTE_MEM_ALIGN uint8_t data_by_slot[2][UI_METER_BUF_BYTES];
    void *data = data_by_slot[slot];
#endif
    lv_draw_buf_t *buf = &card.buf[slot];
    if (lv_draw_buf_init(buf, UI_PX(UI_METER_W), UI_PX(UI_METER_H), UI_METER_FORMAT,
                        LV_DRAW_BUF_STRIDE(UI_PX(UI_METER_W), UI_METER_FORMAT), data, UI_METER_BUF_BYTES) != LV_RESULT_OK) {
#ifdef ESP_PLATFORM
        heap_caps_free(data);
        ESP_LOGE("pc_card", "Could not initialize the meter buffer");
#endif
        return;
    }
    lv_draw_buf_set_flag(buf, LV_IMAGE_FLAGS_MODIFIABLE);
    lv_obj_t *canvas = lv_canvas_create(card.box);
    lv_obj_remove_style_all(canvas);
    lv_obj_set_scrollable(canvas, false);
    lv_obj_set_clickable(canvas, false);
    lv_canvas_set_draw_buf(canvas, buf);
    /* LVGL positions children from the content origin, inside the one-pixel border. */
    lv_obj_set_pos(canvas, UI_PX(7 + 52 * slot), UI_PX(METER_Y - 1));
    card.canvas[slot] = canvas;
    card.shown_metric[slot] = PC_METRIC_COUNT;
}

void ui_pc_card_create(lv_obj_t *parent, int x, int y)
{
    memset(&card, 0, sizeof(card));
    card.box = ui_rect(parent, x, y, CARD_W, CARD_H, Color_CARD);
    lv_obj_set_style_border_width(card.box, UI_PX(1), 0);
    lv_obj_set_style_border_post(card.box, true, 0);
    ui_border_color(card.box, Color_EDGE);
    /* Own gestures starting on the card, with press lock to avoid a release
     * over a neighboring button turning into a click. */
    lv_obj_set_clickable(card.box, true);
    lv_obj_set_press_lock(card.box, true);
    for (unsigned i = 0; i < 2; ++i) {
        create_meter(i);
        card.pager[i] = ui_rect(card.box, 47 + 7 * i, 49, 6, 2, i == 0 ? Color_ACCENT : Color_EDGE);
    }
    ui_pc_card_update((pc_readings_t){0}, PC_THERMAL_UNKNOWN);
}
