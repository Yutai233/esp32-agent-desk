#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "firmware_build.h"

#define FW_RELEASE_TTL_US INT64_C(10000000)
#define FW_RELEASE_VERSION_SIZE 13 /* v999.999.999 plus NUL */
#define FW_RELEASE_VERSION_PARTS 3

typedef struct {
    uint8_t sha[FW_SHA_BYTES];
    uint8_t mac[FW_MAC_BYTES];
    bool has_sha, has_mac;
    char version[FW_RELEASE_VERSION_SIZE];
} firmware_identity_t;

typedef enum {
    FW_RELEASE_CHECKING, FW_RELEASE_OK, FW_RELEASE_NONE, FW_RELEASE_ERROR,
} firmware_release_status_t;

typedef struct {
    firmware_release_status_t status;
    char version[FW_RELEASE_VERSION_SIZE];
    char checked[FW_FLASH_TIME_SIZE];  /* Last successful check, in host local time. */
} firmware_release_t;

/* Same canonical stable tag grammar as the release build and host lookup. */
static inline bool firmware_version_parse(const char *tag, uint16_t parts[FW_RELEASE_VERSION_PARTS])
{
    if (*tag++ != 'v') return false;
    for (unsigned i = 0; i < FW_RELEASE_VERSION_PARTS; ++i) {
        if (*tag < '0' || *tag > '9') return false;
        const char *start = tag;
        uint16_t part = 0;
        do {
            if (tag - start == 3 || (tag != start && *start == '0')) return false;
            part = (uint16_t)(part * 10 + (*tag++ - '0'));
        } while (*tag >= '0' && *tag <= '9');
        if (parts) parts[i] = part;
        if (i + 1 == FW_RELEASE_VERSION_PARTS) return *tag == '\0';
        if (*tag++ != '.') return false;
    }
    return false;
}
