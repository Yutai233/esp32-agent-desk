include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

idf_component_register(
    SRCS main.c ${BUDDY_SHARED_SOURCES}
         device/board.c device/device.c device/power_axp2101.c device/prefs_nvs.c
         device/dsh_cache_nvs.c device/orientation.c device/board_metrics.c
         "${BUDDY_BRIDGE_PROTOCOL_SOURCE}" bridge/bridge_rx.c
    INCLUDE_DIRS .
    PRIV_INCLUDE_DIRS ${BUDDY_MODULE_INCLUDE_DIRS}
    PRIV_REQUIRES esp_timer esp_lcd spi_flash esp_driver_i2c nvs_flash esp_driver_usb_serial_jtag bt esp_hw_support
)

if(CONFIG_BUDDY_BRIDGE_BLE)
    target_sources(${COMPONENT_LIB} PRIVATE bridge/bridge_ble.c)
endif()
