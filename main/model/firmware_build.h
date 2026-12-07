#pragma once

#include <stdbool.h>
#include <stdint.h>

#define FW_BUILD_TTL_US INT64_C(10000000)
#define FW_SHA_BYTES 32
#define FW_MAC_BYTES 6
#define FW_FLASH_TIME_SIZE 12   /* MM-DD HH:MM plus NUL */
#define FW_FLASH_RECORDS_MAX 4

/* Full ELF SHA for comparison. The UI only shows the first eight digits. */
typedef struct {
    bool has_build;
    uint8_t sha[FW_SHA_BYTES];
    uint8_t flash_count;
    struct {
        uint8_t mac[FW_MAC_BYTES];
        char time[FW_FLASH_TIME_SIZE];
    } flashes[FW_FLASH_RECORDS_MAX];
} firmware_build_t;
