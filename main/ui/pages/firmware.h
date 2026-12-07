#pragma once

#include "lvgl.h"

enum { UI_FIRMWARE_WIDTH = 180 };

typedef enum {
    UI_FIRMWARE_MATCH,
    UI_FIRMWARE_MISMATCH,
    UI_FIRMWARE_OFFLINE,
    UI_FIRMWARE_NO_BUILD,
} ui_firmware_status_t;

typedef enum {
    UI_FIRMWARE_ONLINE_CHECKING,
    UI_FIRMWARE_ONLINE_LATEST,
    UI_FIRMWARE_ONLINE_UPDATE,
    UI_FIRMWARE_ONLINE_DEVELOPMENT,
    UI_FIRMWARE_ONLINE_NO_RELEASE,
    UI_FIRMWARE_ONLINE_ERROR,
    UI_FIRMWARE_ONLINE_OFFLINE,
    UI_FIRMWARE_ONLINE_AHEAD,
} ui_firmware_online_status_t;

/* Create the contents of the 180×240 logical drawer panel. */
void ui_firmware_create(lv_obj_t *page);
void ui_firmware_update(const char *build, const char *running, const char *flash, ui_firmware_status_t status);
/* Reset the tab before exposing the drawer on a new opening. */
void ui_firmware_select_online(void);
void ui_firmware_online_update(const char *running, const char *latest, const char *checked,
                               ui_firmware_online_status_t status);
