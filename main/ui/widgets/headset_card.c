#include "widgets/headset_card.h"

#include <string.h>
#include "fonts/pixel_font.h"
#include "widgets/pixel_meter.h"
#include "widgets/primitives.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

#define HEADSET_GREEN 0x3EF0
#define HEADSET_AMBER 0xF524
#define HEADSET_RED 0xFA8A
#define WAVE_STEP_US INT64_C(200000)
#define BAR_COUNT 5
#define BAR_X 54 /* Card content origin excludes the 1px border. */
#define BAR_BASE 44 /* Exclusive bottom edge, the baseline itself is not drawn. */

static struct {
    lv_obj_t *label, *dot, *meter, *bars[BAR_COUNT];
    lv_draw_buf_t buf;
    headset_connection_t connection;
    int battery;
    int64_t wave_tick;
    unsigned phase;
    bool bars_visible, wave_moving;
} card;

static void create_meter(lv_obj_t *box)
{
#ifdef ESP_PLATFORM
    void *data = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, UI_METER_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        ESP_LOGE("headset_card", "Could not allocate the PSRAM meter");
        return;
    }
#else
    static LV_ATTRIBUTE_MEM_ALIGN uint8_t buffer[UI_METER_BUF_BYTES];
    void *data = buffer;
#endif
    if (lv_draw_buf_init(&card.buf, UI_PX(UI_METER_W), UI_PX(UI_METER_H), UI_METER_FORMAT,
                        LV_DRAW_BUF_STRIDE(UI_PX(UI_METER_W), UI_METER_FORMAT), data, UI_METER_BUF_BYTES) != LV_RESULT_OK) {
#ifdef ESP_PLATFORM
        heap_caps_free(data);
        ESP_LOGE("headset_card", "Could not initialize the meter buffer");
#endif
        return;
    }
    lv_draw_buf_set_flag(&card.buf, LV_IMAGE_FLAGS_MODIFIABLE);
    card.meter = lv_canvas_create(box);
    lv_obj_remove_style_all(card.meter);
    lv_obj_set_scrollable(card.meter, false);
    lv_obj_set_clickable(card.meter, false);
    lv_canvas_set_draw_buf(card.meter, &card.buf);
    lv_obj_set_pos(card.meter, UI_PX(7), UI_PX(7));
}

uint16_t ui_headset_battery_color(int battery)
{
    return battery < 0 ? Color_MUTED : battery >= 60 ? HEADSET_GREEN :
           battery <= 15 ? HEADSET_RED : HEADSET_AMBER;
}

static void draw_meter(bool connected, int battery)
{
    if (!card.meter) return;
    const uint16_t color = ui_headset_battery_color(battery);
    const unsigned fill = battery > 0 ? (unsigned)battery * 10 : 0;
    ui_meter_base(&card.buf, fill, fill ? color : Color_EDGE);
    if (connected) {
        static const uint16_t earbuds[] = {
            0x380E, 0x7C1F, 0xFE7F, 0xDE7B, 0x7E7E, 0x3E7C,
            0x0E70, 0x0C30, 0x0C30, 0, 0x0C30,
        };
        static const uint16_t stripes[] = {0x0C30};
        ui_meter_reading(&card.buf, battery, battery >= 0, true, 32);
        ui_meter_mask(&card.buf, 12, 27, 16, 11, earbuds, color);
        ui_meter_mask(&card.buf, 12, 36, 16, 1, stripes, 0);
    }
    lv_draw_buf_flush_cache(&card.buf, NULL);
    lv_obj_invalidate(card.meter);
}

static void draw_wave(int level, int64_t now_us)
{
    static const uint8_t wave[] = {7, 5, 2, 1, 2, 5};
    const bool visible = level >= 0;
    const bool moving = level > 0;
    const int64_t tick = now_us / WAVE_STEP_US;
    const bool was_visible = card.bars_visible;
    if (was_visible != visible) {
        for (unsigned i = 0; i < BAR_COUNT; ++i) ui_visible(card.bars[i], visible);
        card.bars_visible = visible;
    }
    if (!visible) {
        card.wave_moving = false;
        return;
    }
    if (was_visible && card.wave_moving == moving && (!moving || tick == card.wave_tick)) return;
    if (!moving || !card.wave_moving) card.phase = 0;
    else card.phase = (card.phase + (unsigned)((tick - card.wave_tick) % 6)) % 6;
    card.wave_moving = moving;
    card.wave_tick = tick;
    for (unsigned i = 0; i < BAR_COUNT; ++i) {
        const int height = 2 + (level * wave[(i + 6 - card.phase) % 6] + 2) / 3;
        lv_obj_set_y(card.bars[i], UI_PX(BAR_BASE - height));
        lv_obj_set_height(card.bars[i], UI_PX(height));
    }
}

void ui_headset_card_update(headset_status_t status, int64_t now_us)
{
    const bool connected = status.connection == HEADSET_CONNECTED;
    const int battery = connected ? status.battery_pct : HEADSET_UNKNOWN_VALUE;
    const bool changed = status.connection != card.connection;
    if (changed) {
        lv_label_set_text_static(card.label, connected ? "已连接" :
                                  status.connection == HEADSET_DISCONNECTED ? "未连接" : "状态未知");
        ui_fill_color(card.dot, connected ? HEADSET_GREEN : Color_MUTED);
    }
    if (changed || battery != card.battery) draw_meter(connected, battery);
    card.connection = status.connection;
    card.battery = battery;
    draw_wave(connected ? status.audio_level : HEADSET_UNKNOWN_VALUE, now_us);
}

void ui_headset_card_create(lv_obj_t *parent, int x, int y)
{
    memset(&card, 0, sizeof(card));
    card.battery = -2; /* Force the first empty meter to draw. */
    lv_obj_t *box = ui_rect(parent, x, y, 108, 56, Color_CARD);
    lv_obj_set_style_border_width(box, UI_PX(1), 0);
    lv_obj_set_style_border_post(box, true, 0);
    ui_border_color(box, Color_EDGE);
    create_meter(box);
    card.dot = ui_rect(box, BAR_X, 12, 5, 5, Color_MUTED);
    card.label = ui_label(box, 62, 9, 42, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "状态未知");
    lv_obj_set_style_text_font(card.label, &buddy_pixel_20, 0);
    for (unsigned i = 0; i < BAR_COUNT; ++i) {
        card.bars[i] = ui_rect(box, BAR_X + 9 * i, BAR_BASE - 2, 5, 2, Color_ACCENT);
        ui_visible(card.bars[i], false);
    }
    ui_headset_card_update((headset_status_t){HEADSET_UNKNOWN, -1, -1, false}, 0);
}
