#pragma once

#include <stdint.h>
#include <stddef.h>
#include "bridge_connection.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

/* One connection generation. Odd values own RX (authenticated BLE), even
 * values use USB. A generation change invalidates all incomplete input. */
esp_err_t bridge_ble_start(void);
uint32_t bridge_ble_epoch(void);
void bridge_ble_status(int64_t now_us, buddy_connection_status_t *out);
bool bridge_ble_request(buddy_connection_action_t action);
void bridge_ble_service(void);

#define BRIDGE_BLE_CHUNK_MAX 244
/* Output buffer must be at least BRIDGE_BLE_CHUNK_MAX bytes. */
size_t bridge_ble_read(uint32_t *epoch, uint8_t *out, TickType_t wait);
