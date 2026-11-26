#include "board.h"
#include "device/touch_rotation.h"

#include <inttypes.h>
#include "bsp/display.h"
#include "bsp/touch.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lv_adapter_input.h"

static const char *TAG = "buddy_board";

_Static_assert(BSP_LCD_H_RES == BSP_LCD_V_RES, "board rotation requires a square display");

static void IRAM_ATTR touch_interrupt(esp_lcd_touch_handle_t touch, void *ctx)
{
    (void)touch;
    buddy_board_t *board = ctx;
    atomic_store_explicit(&board->touch_pending, true, memory_order_relaxed);
}

static esp_err_t read_touch(esp_lcd_touch_handle_t touch, esp_lcd_touch_point_data_t *points,
                            uint8_t *count, uint8_t max_count, void *ctx)
{
    buddy_board_t *board = ctx;
    atomic_store_explicit(&board->touch_pending, false, memory_order_relaxed);

    /* The adapter's original read path (including BSP swap/mirror flags)
     * is the zero-degree coordinate system. Keep it intact. */
    (void)esp_lcd_touch_read_data(touch);
    esp_err_t err = esp_lcd_touch_get_data(touch, points, count, max_count);
    if (err != ESP_OK || board->rotation_degrees == 0) return err;

    for (uint8_t i = 0; i < *count; ++i) {
        buddy_touch_map(board->rotation_degrees, BSP_LCD_H_RES - 1, &points[i].x, &points[i].y);
    }
    return ESP_OK;
}

static void round_area(lv_event_t *event)
{
    lv_area_t *a = lv_event_get_param(event);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

esp_err_t buddy_board_start(buddy_board_t *board)
{
    /* Use the BSP's LCD and touch constructors, keeping the panel handle for
     * true display-off. Display and touch registration match BSP defaults. */
    const bsp_display_cfg_t cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
        .touch_flags = {.swap_xy = 1, .mirror_y = 1},
    };
    const bsp_display_config_t lcd = {
        .max_transfer_sz = BSP_LCD_H_RES * BSP_LCD_V_RES * BSP_LCD_BITS_PER_PIXEL / 8,
    };
    ESP_RETURN_ON_ERROR(esp_lv_adapter_init(&cfg.lv_adapter_cfg), TAG, "LVGL init");
    ESP_RETURN_ON_ERROR(bsp_display_new(&lcd, &board->panel, &board->io), TAG, "LCD init");
    ESP_RETURN_ON_ERROR(buddy_board_light(board, 0), TAG, "initial dim");
    const esp_lv_adapter_display_config_t display_cfg = {
        .panel = board->panel,
        .panel_io = board->io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = cfg.rotation,
            .hor_res = BSP_LCD_H_RES,
            .ver_res = BSP_LCD_V_RES,
            /* Internal DMA-capable strips avoid the SPI driver's per-flush bounce
             * allocation. Two 16-line RGB565 strips use about 30 KiB total. */
            .buffer_height = 16,
            .use_psram = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = cfg.tear_avoid_mode,
    };
    board->display = esp_lv_adapter_register_display(&display_cfg);
    ESP_RETURN_ON_FALSE(board->display, ESP_FAIL, TAG, "display registration");
    lv_display_add_event_cb(board->display, round_area, LV_EVENT_INVALIDATE_AREA, NULL);

    esp_lcd_touch_handle_t touch = NULL;
    ESP_RETURN_ON_ERROR(bsp_touch_new(&cfg, &touch), TAG, "touch init");
    board->rotation_degrees = 0;
    atomic_init(&board->touch_pending, false);
    esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(board->display, touch);
    touch_cfg.callbacks.on_interrupt = touch_interrupt;
    touch_cfg.callbacks.custom_touch_read = read_touch;
    touch_cfg.callbacks.user_ctx = board;
    board->touch = esp_lv_adapter_register_touch(&touch_cfg);
    ESP_RETURN_ON_FALSE(board->touch, ESP_FAIL, TAG, "touch registration");
    return esp_lv_adapter_start();
}

static bool touch_is_busy(const buddy_board_t *board)
{
    return lv_indev_get_state(board->touch) == LV_INDEV_STATE_PRESSED ||
           atomic_load_explicit(&board->touch_pending, memory_order_relaxed);
}

esp_err_t buddy_board_set_rotation(buddy_board_t *board, unsigned degrees)
{
    /* Buddy's BSP init uses MADCTL A0; it is our 0, not BSP_ROTATE_0.
     * Keep this command order paired with buddy_touch_map(). */
    static const bsp_display_rotation_t rotations[] = {
        BSP_DISPLAY_ROTATE_270, BSP_DISPLAY_ROTATE_180,
        BSP_DISPLAY_ROTATE_90, BSP_DISPLAY_ROTATE_0,
    };
    if (!board || degrees > 270 || degrees % 90 != 0) return ESP_ERR_INVALID_ARG;
    if (!board->display || !board->io || !board->touch) return ESP_ERR_INVALID_STATE;
    if (degrees == board->rotation_degrees) return ESP_OK;
    if (touch_is_busy(board)) return ESP_ERR_INVALID_STATE;

    /* The LVGL lock prevents new flushes. The QSPI parameter path drains
     * queued color DMA even with no command, so recheck touch after waiting. */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(board->io, -1, NULL, 0), TAG, "drain display DMA");
    if (touch_is_busy(board)) return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_ERROR(bsp_display_rotation_set(rotations[degrees / 90]), TAG, "set display rotation");
    board->rotation_degrees = degrees;

    /* Leave LVGL in its original geometry and let normal refresh repaint
     * the whole frame with the new hardware address order. */
    lv_obj_t *screen = lv_display_get_screen_active(board->display);
    if (screen) lv_obj_invalidate(screen);
    ESP_LOGI(TAG, "display rotation: %u deg", degrees);
    return ESP_OK;
}

esp_err_t buddy_board_light(buddy_board_t *board, unsigned percent)
{
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    /* CO5300 QSPI encoding, same command as the BSP brightness setter.
     * Report transfer failure rather than silently losing it in the BSP. */
    uint8_t level = (uint8_t)(percent * 255 / 100);
    return esp_lcd_panel_io_tx_param(board->io, (0x02 << 24) | (0x51 << 8), &level, 1);
}

esp_err_t buddy_board_screen(buddy_board_t *board, bool on)
{
    return esp_lcd_panel_disp_on_off(board->panel, on);
}

static void check_event(lv_event_t *event)
{
    buddy_board_t *board = lv_event_get_user_data(event);
    lv_obj_t *target = lv_event_get_target_obj(event);
    uintptr_t item = (uintptr_t)lv_obj_get_user_data(target);
    lv_point_t p;
    lv_indev_get_point(board->touch, &p);
    if (item < 5) {
        lv_obj_set_style_bg_color(target, lv_color_hex(0x275C45), 0);
        ESP_LOGI(TAG, "M0 target %u touched at (%" PRId32 ", %" PRId32 ")", (unsigned)item + 1, p.x, p.y);
        return;
    }
    static unsigned light = 100;
    const unsigned next = light == 100 ? 20 : 100;
    const esp_err_t err = buddy_board_light(board, next);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "M0 brightness transfer: %s", esp_err_to_name(err));
        return;
    }
    light = next;
    lv_label_set_text(lv_obj_get_child(target, 0), light == 20 ? "20% -> 100%" : "100% -> 20%");
    ESP_LOGI(TAG, "M0 brightness %u%%", light);
}

void buddy_board_check(buddy_board_t *board)
{
    lv_obj_t *screen = lv_display_get_screen_active(board->display);
    lv_obj_remove_style_all(screen);
    lv_obj_set_scrollable(screen, false);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x16161C), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    static const uint32_t colors[] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF, 0x000000};
    static const char *const names[] = {"RED", "GREEN", "BLUE", "WHITE", "BLACK"};
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *sample = lv_obj_create(screen);
        lv_obj_remove_style_all(sample);
        lv_obj_set_clickable(sample, false);
        lv_obj_set_scrollable(sample, false);
        lv_obj_set_pos(sample, i * 96, 89);
        lv_obj_set_size(sample, 96, 85);
        lv_obj_set_style_bg_color(sample, lv_color_hex(colors[i]), 0);
        lv_obj_set_style_bg_opa(sample, LV_OPA_COVER, 0);
        lv_obj_t *caption = lv_label_create(sample);
        lv_label_set_text_static(caption, names[i]);
        lv_obj_set_style_text_color(caption, lv_color_hex(i == 1 || i == 3 ? 0 : 0xFFFFFF), 0);
        lv_obj_center(caption);
    }
    static const int positions[][4] = {
        {0, 0, 78, 78}, {402, 0, 78, 78}, {0, 402, 78, 78},
        {402, 402, 78, 78}, {201, 201, 78, 78}, {145, 308, 190, 66}
    };
    static const char *const labels[] = {"1 TL", "2 TR", "3 BL", "4 BR", "5 CTR", "100% -> 20%"};
    for (unsigned i = 0; i < 6; ++i) {
        lv_obj_t *target = lv_button_create(screen);
        lv_obj_set_pos(target, positions[i][0], positions[i][1]);
        lv_obj_set_size(target, positions[i][2], positions[i][3]);
        lv_obj_set_user_data(target, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(target, check_event, LV_EVENT_SHORT_CLICKED, board);
        lv_obj_t *label = lv_label_create(target);
        lv_label_set_text_static(label, labels[i]);
        lv_obj_center(label);
    }
}
