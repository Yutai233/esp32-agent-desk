#pragma once

#include <stdatomic.h>
#include "bsp/esp-bsp.h"
#include "esp_lcd_panel_io.h"

typedef struct {
    lv_display_t *display;  // LVGL 的显示对象
    lv_indev_t *touch;  // LVGL 的触摸输入对象
    esp_lcd_panel_handle_t panel;    // 底层屏幕驱动的句柄
    esp_lcd_panel_io_handle_t io;   // 给屏幕发送命令的接口句柄
    unsigned rotation_degrees;  // 相对于原始画面的顺时针角度，仅在 LVGL 锁下访问
    atomic_bool touch_pending;  // 板级内部：IRQ 已发出、LVGL 尚未读取触摸数据
} buddy_board_t;

esp_err_t buddy_board_start(buddy_board_t *board);
esp_err_t buddy_board_light(buddy_board_t *board, unsigned percent);
esp_err_t buddy_board_screen(buddy_board_t *board, bool on);
/* Call with the LVGL lock held (or from the LVGL task); 0 is the original
 * Buddy orientation. ESP_ERR_INVALID_STATE can mean touch is active/pending. */
esp_err_t buddy_board_set_rotation(buddy_board_t *board, unsigned degrees);
void buddy_board_check(buddy_board_t *board);
