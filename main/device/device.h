#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "dsh_model.h"

/* Board power telemetry, independent of the DSH simulator. */
typedef struct {
    bool valid;
    bool present;
    bool usb;
    bool charging;
    int percent; /* -1 when no valid gauge value is available. */
} buddy_power_t;

/* Stable IDs used by the NVS layout. Append new types rather than renumbering. */
typedef enum {
    BUDDY_CARD_PC, BUDDY_CARD_HEADSET, BUDDY_CARD_GIT,
    BUDDY_CARD_BALANCE, BUDDY_CARD_TOKENS, BUDDY_CARD_COUNT,
} buddy_card_id_t;

#define BUDDY_HOME_SLOT_COUNT 3

/* Stable IDs used by the NVS layout. */
typedef enum {
    BUDDY_SOUND_APPROVAL, BUDDY_SOUND_FINISHED, BUDDY_SOUND_TICK, BUDDY_SOUND_COUNT,
} buddy_sound_id_t;

enum { BUDDY_VOLUME_MAX = 100, BUDDY_VOLUME_STEP = 10 };

typedef struct {
    uint8_t standby_light;
    uint16_t idle_seconds;
    uint16_t off_seconds;
    uint8_t active_light; /* Active display brightness in percent; independent of standby. */
    bool auto_rotate;
    uint16_t rotation_degrees; /* Fixed direction; also the startup fallback in Auto. */
    uint8_t home_cards[BUDDY_HOME_SLOT_COUNT]; /* Top to bottom, no repeats. */
    uint8_t sound_volume[BUDDY_SOUND_COUNT]; /* 0 is mute; other values are gain percentages. */
} buddy_prefs_t;

buddy_prefs_t buddy_prefs_default(void);
bool buddy_prefs_valid(buddy_prefs_t prefs);
bool buddy_home_cards_valid(const uint8_t cards[BUDDY_HOME_SLOT_COUNT]);
/* Returns true for a change. An already placed card swaps with the chosen slot. */
bool buddy_home_cards_assign(uint8_t cards[BUDDY_HOME_SLOT_COUNT], unsigned slot, buddy_card_id_t card);
/* Decode AXP2101 status 0x00/0x01 and gauge 0xA4, or pass -1 for an unread gauge. */
buddy_power_t buddy_power_decode(uint8_t status1, uint8_t status2, int gauge);

/* Init from app_main after BSP touch initializes the I²C bus. LVGL only polls
 * a queue and never performs a bus transaction or writes flash. */
void buddy_device_start(void);
buddy_power_t buddy_device_power(void);
buddy_prefs_t buddy_device_prefs(void);
void buddy_device_save(buddy_prefs_t prefs);
/* Boot cache is loaded before LVGL; restore and update perform no flash I/O.
 * new_host_time is true only for a newly accepted real bridge timestamp. */
void buddy_device_dsh_cache_restore(dsh_model_t *model, int64_t now_us);
void buddy_device_dsh_cache_update(const dsh_model_t *model, bool new_host_time, bool final_checkpoint);

/* UI-thread controls. The worker returns only a fresh, stable angle for the
 * current enable cycle. No I²C access from the LVGL thread. */
void buddy_device_orientation_enable(bool enabled);
bool buddy_device_orientation_angle(uint16_t *degrees);
