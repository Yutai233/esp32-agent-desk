#include "power_axp2101.h"

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static i2c_master_dev_handle_t pmic;

void buddy_axp2101_start(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x34,
        .scl_speed_hz = 100000,
    };
    if (bus && i2c_master_bus_add_device(bus, &cfg, &pmic) != ESP_OK) {
        ESP_LOGW("buddy_device", "AXP2101 registration failed");
    }
}

buddy_power_t buddy_axp2101_read(void)
{
    buddy_power_t missing = {.percent = -1};
    if (!pmic) return missing;
    /* Same read-only register map as Waveshare's XPowersAXP2101 example:
     * address 0x34, presence/VBUS in 0x00, direction/VBUS in 0x01, gauge 0xA4. */
    uint8_t reg = 0x00, status[2];
    if (i2c_master_transmit_receive(pmic, &reg, 1, &status[0], 1, 30) != ESP_OK) return missing;
    reg = 0x01;
    if (i2c_master_transmit_receive(pmic, &reg, 1, &status[1], 1, 30) != ESP_OK) return missing;
    uint8_t raw = 0;
    int gauge = -1;
    if (status[0] & (1u << 3)) {
        reg = 0xA4;
        if (i2c_master_transmit_receive(pmic, &reg, 1, &raw, 1, 30) == ESP_OK) gauge = raw;
    }
    return buddy_power_decode(status[0], status[1], gauge);
}
