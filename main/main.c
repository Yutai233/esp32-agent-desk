#include "board.h"
#include "audio/desk_audio.h"
#include "bridge_rx.h"
#include "device.h"
#include "ui.h"

#include <inttypes.h>
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#ifdef CONFIG_BUDDY_BRIDGE_BLE
#include "bridge_ble.h"
#endif

void app_main(void)
{
    static buddy_board_t board;
    esp_chip_info_t chip;
    uint32_t flash_size = 0;

    esp_chip_info(&chip);

    ESP_ERROR_CHECK(esp_flash_get_size(NULL, &flash_size));

    ESP_LOGI("buddy", "ESP32-S3 rev %d, %d cores, flash=%" PRIu32 ", PSRAM heap=%zu bytes",
             chip.revision, chip.cores, flash_size, heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    ESP_ERROR_CHECK(buddy_board_start(&board));

#ifndef CONFIG_BUDDY_BOARD_CHECK
    buddy_ds_poll_fn source = NULL;
#ifndef CONFIG_BUDDY_DEMO_SOURCE
    /* A failed receiver leaves the real-mode UI offline, not in demo. */
    const esp_err_t rx_error = bridge_rx_start();
    if (rx_error != ESP_OK) ESP_LOGE("buddy", "bridge RX unavailable: %s", esp_err_to_name(rx_error));
    source = bridge_rx_pop;
#endif
    buddy_device_start();
    /* Start the idle worker before BLE and LVGL consume the remaining internal heap. */
    desk_audio_start();
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    if (rx_error == ESP_OK) {
        const esp_err_t ble_error = bridge_ble_start();
        if (ble_error != ESP_OK) ESP_LOGW("buddy", "BLE RX unavailable: %s", esp_err_to_name(ble_error));
    }
#endif
#endif
    ESP_ERROR_CHECK(esp_lv_adapter_lock(1000));
#ifdef CONFIG_BUDDY_BOARD_CHECK
    buddy_board_check(&board);
    lv_refr_now(board.display);
    ESP_ERROR_CHECK(buddy_board_light(&board, 100));
#else
    buddy_ui_start(&board, source);
#endif
    esp_lv_adapter_unlock();
    ESP_LOGI("buddy", "UI ready; internal DMA free=%zu max block=%zu",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
}
