#include "widgets/air_quality_card.h"

#include <stdio.h>
#include "fonts/pixel_font.h"
#include "widgets/pixel_meter.h"
#include "widgets/primitives.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

#define Color_AQI_OUTLINE 0x632C
#define Color_AQI_GOOD 0x7ECE
#define Color_AQI_MODERATE 0xFFE0
#define Color_AQI_SENSITIVE 0xFC00
#define Color_AQI_UNHEALTHY 0xFA69
#define Color_AQI_VERY_UNHEALTHY 0xB37D
#define Color_AQI_HAZARDOUS 0xC229

enum { BADGE_RIGHT = 103, BADGE_NARROW = 19, BADGE_WIDE = 27 };

static const struct { const char *label; uint16_t color, fill, edge; } level[] = {
    {"暂无", Color_MUTED, 0x2127, 0x52AA},
    {"良好", Color_AQI_GOOD, 0x1944, 0x3348},
    {"中等", Color_AQI_MODERATE, 0x31A1, 0x7BC0},
    {"敏感", Color_AQI_SENSITIVE, 0x3922, 0x9B21},
    {"较差", Color_AQI_UNHEALTHY, 0x38E4, 0x8226},
    {"很差", Color_AQI_VERY_UNHEALTHY, 0x2968, 0x6B12},
    {"危险", Color_AQI_HAZARDOUS, 0x3084, 0x79A7},
};

static struct {
    lv_obj_t *box, *canvas, *title, *status, *pm_prefix, *pm_box, *pm_label, *pager[2];
    lv_draw_buf_t buf;
    air_quality_t latest;
    bool fresh;
    unsigned page;
    int drawn_aqi;
} card;

static void create_meter(void)
{
#ifdef ESP_PLATFORM
    void *data = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, UI_METER_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        ESP_LOGE("air_quality_card", "Could not allocate the PSRAM meter");
        return;
    }
#else
    static LV_ATTRIBUTE_MEM_ALIGN uint8_t pixels[UI_METER_BUF_BYTES];
    void *data = pixels;
#endif
    if (lv_draw_buf_init(&card.buf, UI_PX(UI_METER_W), UI_PX(UI_METER_H), UI_METER_FORMAT,
                         LV_DRAW_BUF_STRIDE(UI_PX(UI_METER_W), UI_METER_FORMAT), data, UI_METER_BUF_BYTES) != LV_RESULT_OK) {
#ifdef ESP_PLATFORM
        heap_caps_free(data);
        ESP_LOGE("air_quality_card", "Could not initialize the meter buffer");
#endif
        return;
    }
    lv_draw_buf_set_flag(&card.buf, LV_IMAGE_FLAGS_MODIFIABLE);
    card.canvas = lv_canvas_create(card.box);
    lv_obj_remove_style_all(card.canvas);
    lv_obj_set_scrollable(card.canvas, false);
    lv_obj_set_clickable(card.canvas, false);
    lv_canvas_set_draw_buf(card.canvas, &card.buf);
    lv_obj_set_pos(card.canvas, UI_PX(7), UI_PX(5));
}

static void draw_meter(int aqi, uint16_t color)
{
    if (!card.canvas || aqi == card.drawn_aqi) return;
    card.drawn_aqi = aqi;
    const unsigned permille = aqi <= 0 ? 0 : aqi >= 500 ? 1000 : (unsigned)aqi * 2;
    ui_meter_base(&card.buf, permille, color);
    ui_meter_aqi_reading(&card.buf, aqi);
    lv_draw_buf_flush_cache(&card.buf, NULL);
    lv_obj_invalidate(card.canvas);
}

static void render(void)
{
    const air_day_t data = card.fresh ? card.latest.days[card.page] : (air_day_t){AIR_MISSING, AIR_MISSING, 0};
    const unsigned aqi_band = air_aqi_band(data.aqi);
    const unsigned pm_band = data.pm25_band;
    draw_meter(data.aqi, level[aqi_band].color);
    ui_text(card.status, card.latest.selected ? level[aqi_band].label : "未选");
    ui_text_color(card.status, level[aqi_band].color);
    ui_text(card.title, card.page == 0 ? "今日" : "明日");
    ui_fill_color(card.pager[0], card.page == 0 ? Color_ACCENT : Color_EDGE);
    ui_fill_color(card.pager[1], card.page == 1 ? Color_ACCENT : Color_EDGE);

    char pm[sizeof("999.9")];
    const unsigned tenths = (unsigned)data.pm25_tenths;
    bool wide = false;
    if (tenths > AIR_PM25_MAX) snprintf(pm, sizeof(pm), "--");
    else if (tenths % 10 == 0) snprintf(pm, sizeof(pm), "%u", tenths / 10);
    else {
        snprintf(pm, sizeof(pm), "%u.%u", tenths / 10, tenths % 10);
        wide = tenths >= 100;
    }
    const int width = wide ? BADGE_WIDE : BADGE_NARROW;
    if (lv_obj_get_style_width(card.pm_box, 0) != UI_PX(width)) {
        lv_obj_set_x(card.pm_box, UI_PX(BADGE_RIGHT - width));
        lv_obj_set_width(card.pm_box, UI_PX(width));
        lv_obj_set_width(card.pm_label, UI_PX(width));
        lv_obj_set_style_text_font(card.pm_prefix, wide ? &buddy_git_meta_20 : &buddy_pixel_24, 0);
        lv_obj_set_style_text_font(card.pm_label, wide ? &buddy_git_meta_20 : &buddy_pixel_24, 0);
        lv_obj_set_x(card.pm_prefix, UI_PX(wide ? 48 : 52));
        lv_obj_set_width(card.pm_prefix, UI_PX(wide ? 28 : 32));
        lv_obj_set_style_text_letter_space(card.pm_prefix, wide ? -1 : -2, 0);
        lv_obj_set_y(card.pm_prefix, UI_PX(wide ? 30 : 29));
        lv_obj_set_y(card.pm_label, UI_PX(wide ? 1 : 0));
    }
    ui_text(card.pm_label, pm);
    ui_text_color(card.pm_label, level[pm_band].color);
    ui_fill_color(card.pm_box, level[pm_band].fill);
    ui_border_color(card.pm_box, level[pm_band].edge);
}

void ui_air_quality_card_update(const air_quality_t *data, bool fresh)
{
    const air_day_t *day = &data->days[card.page], *prior = &card.latest.days[card.page];
    const bool changed = card.latest.selected != data->selected || card.fresh != fresh ||
        (fresh && (day->aqi != prior->aqi || day->pm25_tenths != prior->pm25_tenths ||
                   day->pm25_band != prior->pm25_band));
    card.latest = *data;
    card.fresh = fresh;
    if (changed) render();
}

void ui_air_quality_card_set_page(unsigned page)
{
    if (page >= sizeof(card.latest.days) / sizeof(card.latest.days[0]) || page == card.page) return;
    card.page = page;
    render();
}

void ui_air_quality_card_show_pager(bool show)
{
    for (unsigned i = 0; i < 2; ++i) ui_visible(card.pager[i], show);
}

bool ui_air_quality_card_swipe(const lv_point_t *origin, lv_dir_t dir)
{
    lv_area_t rect;
    lv_obj_get_coords(card.box, &rect);
    if (origin->x < rect.x1 || origin->x > rect.x2 || origin->y < rect.y1 || origin->y > rect.y2) return false;
    ui_air_quality_card_set_page(dir == LV_DIR_LEFT ? 1u : 0u);
    return true; /* The card consumes outward swipes too, like the PC card. */
}

static void post_border(lv_obj_t *obj, unsigned physical_width, uint16_t color)
{
    lv_obj_set_style_border_width(obj, physical_width, 0);
    lv_obj_set_style_border_post(obj, true, 0);
    ui_border_color(obj, color);
}

void ui_air_quality_card_create(lv_obj_t *parent, int x, int y)
{
    card.drawn_aqi = AIR_MISSING - 1;
    card.box = ui_rect(parent, x, y, 108, 56, Color_CARD);
    post_border(card.box, UI_PX(1), Color_EDGE);
    lv_obj_set_clickable(card.box, true);
    lv_obj_set_press_lock(card.box, true);
    create_meter();
    card.status = ui_label(card.box, 7, 40, 40, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "未选");
    card.title = ui_label(card.box, 53, 10, 26, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "今日");
    lv_obj_t *aqi_box = ui_rect(card.box, 79, 10, 23, 14, Color_CARD);
    lv_obj_set_style_bg_opa(aqi_box, LV_OPA_TRANSP, 0);
    post_border(aqi_box, 1, Color_AQI_OUTLINE);
    ui_label(aqi_box, 0, 1, 23, 12, LV_TEXT_ALIGN_CENTER, Color_INK, "AQI");
    card.pm_prefix = ui_label(card.box, 52, 29, 32, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "PM2.5:");
    lv_obj_set_style_text_letter_space(card.pm_prefix, -2, 0);
    card.pm_box = ui_rect(card.box, BADGE_RIGHT - BADGE_NARROW, 29, BADGE_NARROW, 12, Color_CARD);
    post_border(card.pm_box, 1, Color_EDGE);
    card.pm_label = ui_label(card.pm_box, 0, 0, BADGE_NARROW, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "--");
    for (unsigned i = 0; i < 2; ++i) card.pager[i] = ui_rect(card.box, 47 + 7 * i, 50, 6, 2, Color_EDGE);
    render();
}
