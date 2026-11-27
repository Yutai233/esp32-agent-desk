#include "whale_widget.h"

#include <string.h>

#include "ui_theme.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

#define WHALE_DISPLAY_W UI_PX(UI_WHALE_W)
#define WHALE_DISPLAY_H UI_PX(UI_WHALE_H)
#define WHALE_DRAW_FORMAT LV_COLOR_FORMAT_RGB565
#define WHALE_DRAW_BYTES LV_DRAW_BUF_SIZE(WHALE_DISPLAY_W, WHALE_DISPLAY_H, WHALE_DRAW_FORMAT)

/* 8:3 nearest-neighbor enlarges each group of three pixels to 3+3+2. */
_Static_assert(UI_PX(UI_WHALE_SCALE_NUM) == 8 && UI_WHALE_SCALE_DEN == 3 &&
               WHALE_W % 3 == 0 && UI_WHALE_VISIBLE_ROWS % 3 == 0 &&
               (int)UI_WHALE_VISIBLE_ROWS <= (int)WHALE_H, "whale replication grid");

static inline unsigned scaled_run(unsigned source_pos)
{
    return source_pos % 3 == 2 ? 2 : 3;
}
static lv_draw_buf_t whale_buf;
#ifdef ESP_PLATFORM
static uint8_t *decoded_pixels;
#else
static uint8_t decoded_pixels[WHALE_W * WHALE_H];
#endif

static bool init_draw_buf(void)
{
    if (whale_buf.data) return true;
#ifdef ESP_PLATFORM
    /* Both the canvas and its decode scratch are CPU-only, not LCD DMA strips. */
    uint8_t *pixels = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN,
                                             WHALE_DRAW_BYTES + WHALE_W * WHALE_H,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        ESP_LOGE("whale", "Could not allocate the PSRAM canvas");
        return false;
    }
#else
    static LV_ATTRIBUTE_MEM_ALIGN uint8_t pixels[WHALE_DRAW_BYTES];
#endif
    if (lv_draw_buf_init(&whale_buf, WHALE_DISPLAY_W, WHALE_DISPLAY_H, WHALE_DRAW_FORMAT,
                         LV_DRAW_BUF_STRIDE(WHALE_DISPLAY_W, WHALE_DRAW_FORMAT), pixels,
                         WHALE_DRAW_BYTES) != LV_RESULT_OK) {
#ifdef ESP_PLATFORM
        heap_caps_free(pixels);
        ESP_LOGE("whale", "Could not initialize the draw buffer");
#endif
        return false;
    }
#ifdef ESP_PLATFORM
    decoded_pixels = pixels + WHALE_DRAW_BYTES;
#endif
    lv_draw_buf_set_flag(&whale_buf, LV_IMAGE_FLAGS_MODIFIABLE);
    return true;
}

static lv_obj_t *canvas;
static uint16_t palette565[WHALE_PALETTE_COUNT];
static uint16_t shown_frame;

static uint16_t composite_rgb565(const uint8_t rgba[4], lv_color_t bg)
{
    const unsigned a = rgba[3];
    const unsigned r = (rgba[0] * a + bg.red   * (255 - a) + 127) / 255;
    const unsigned g = (rgba[1] * a + bg.green * (255 - a) + 127) / 255;
    const unsigned b = (rgba[2] * a + bg.blue  * (255 - a) + 127) / 255;
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

void ui_whale_create(lv_obj_t *parent, uint16_t bg_rgb565)
{
    if (!init_draw_buf()) return;
    const lv_color_t bg = ui_color(bg_rgb565);
    for (unsigned i = 0; i < WHALE_PALETTE_COUNT; ++i) {
        palette565[i] = composite_rgb565(whale_palette_rgba[i], bg);
    }
    canvas = lv_canvas_create(parent);
    lv_obj_remove_style_all(canvas);
    lv_obj_set_clickable(canvas, false);
    lv_obj_set_scrollable(canvas, false);
    lv_canvas_set_draw_buf(canvas, &whale_buf);
    lv_obj_align(canvas, LV_ALIGN_CENTER, 0, 0);
    shown_frame = UINT16_MAX;
    ui_whale_show(whale_clips[WHALE_ANIM_IDLE].steps[0].frame_id);
}

void ui_whale_show(uint16_t frame_id)
{
    if (!canvas || frame_id == shown_frame) return;
    if (!whale_decode_update(shown_frame, frame_id, decoded_pixels)) {
        shown_frame = UINT16_MAX;
        return;
    }
    shown_frame = frame_id;
    const uint8_t *src = decoded_pixels;
    const uint32_t stride = whale_buf.header.stride;
    uint8_t *row = whale_buf.data;
    for (unsigned y = 0; y < UI_WHALE_VISIBLE_ROWS; ++y) {
        uint8_t *dst = row;
        for (unsigned x = 0; x < WHALE_W; ++x) {
            const uint16_t color = palette565[*src++];
            for (unsigned repeat = scaled_run(x); repeat > 0; --repeat) {
                /* LVGL RGB565 is little endian on both the board and host targets. */
                *dst++ = (uint8_t)color;
                *dst++ = (uint8_t)(color >> 8);
            }
        }
        const unsigned copies = scaled_run(y);
        for (unsigned repeat = 1; repeat < copies; ++repeat) {
            memcpy(row + repeat * stride, row, WHALE_DISPLAY_W * sizeof(uint16_t));
        }
        row += copies * stride;
    }
    lv_draw_buf_flush_cache(&whale_buf, NULL);
    lv_obj_invalidate(canvas);
}
