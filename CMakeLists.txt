cmake_minimum_required(VERSION 3.16)

set(IDF_TARGET esp32s3)
# The normal firmware includes USB and BLE. Explicit profiles can override this.
if(NOT DEFINED SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.ble")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ESP32_Agent_Desk)
