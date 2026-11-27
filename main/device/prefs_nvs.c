#include "prefs_nvs.h"

#include "sdkconfig.h"

#ifndef CONFIG_BUDDY_QUICK_SLEEP
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "buddy_device";
static const char *KEY_V1 = "display_v1";
static const char *KEY_V2 = "display_v2";
static const char *KEY_V3 = "display_v3";
static const char *KEY_V4 = "display_v4";
static const char *KEY_V5 = "prefs_v5";
static nvs_handle_t store;

enum {
    CARD_SHIFT = 43, CARD_BITS = 3, V4_BITS = CARD_SHIFT + CARD_BITS * BUDDY_HOME_SLOT_COUNT,
    VOLUME_BITS = 4, V5_BITS = V4_BITS + VOLUME_BITS * BUDDY_SOUND_COUNT,
};
_Static_assert(BUDDY_CARD_COUNT <= (1u << CARD_BITS) && V5_BITS <= 64 &&
               BUDDY_VOLUME_MAX / BUDDY_VOLUME_STEP < (1u << VOLUME_BITS), "NVS layout overflow");

/* V5 retains the V4 display and card fields and adds three volume detents.
 * Older keys remain read-only, so upgrading keeps the user's settings. */
static uint64_t pack_v5(buddy_prefs_t p)
{
    uint64_t word = (uint64_t)p.standby_light | ((uint64_t)p.idle_seconds << 8) |
                    ((uint64_t)p.off_seconds << 16) | ((uint64_t)p.active_light << 32) |
                    ((uint64_t)(p.rotation_degrees / 90) << 40) | ((uint64_t)p.auto_rotate << 42);
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        word |= (uint64_t)p.home_cards[i] << (CARD_SHIFT + CARD_BITS * i);
    }
    for (unsigned i = 0; i < BUDDY_SOUND_COUNT; ++i) {
        word |= (uint64_t)(p.sound_volume[i] / BUDDY_VOLUME_STEP) << (V4_BITS + VOLUME_BITS * i);
    }
    return word;
}

static bool load_prefs(buddy_prefs_t *out, uint64_t word, unsigned version)
{
    buddy_prefs_t saved = buddy_prefs_default();
    saved.standby_light = (uint8_t)word;
    saved.idle_seconds = (uint8_t)(word >> 8);
    saved.off_seconds = (uint16_t)(word >> 16);
    saved.active_light = (uint8_t)(word >> 32);
    if (version >= 3) {
        saved.rotation_degrees = (uint16_t)(((word >> 40) & 3u) * 90u);
        saved.auto_rotate = ((word >> 42) & 1u) != 0;
    }
    if (version >= 4) {
        for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
            saved.home_cards[i] = (word >> (CARD_SHIFT + CARD_BITS * i)) & ((1u << CARD_BITS) - 1);
        }
    }
    if (version >= 5) {
        for (unsigned i = 0; i < BUDDY_SOUND_COUNT; ++i) {
            saved.sound_volume[i] = ((word >> (V4_BITS + VOLUME_BITS * i)) & ((1u << VOLUME_BITS) - 1)) *
                                    BUDDY_VOLUME_STEP;
        }
    }
    if (!buddy_prefs_valid(saved) || saved.idle_seconds == 5 || saved.off_seconds == 10) return false;
    *out = saved;
    return true;
}

bool buddy_prefs_nvs_start(buddy_prefs_t *boot_prefs)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("buddy", NVS_READWRITE, &store);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "settings storage unavailable: %s", esp_err_to_name(err));
        return false;
    }

    uint64_t word;
    if (nvs_get_u64(store, KEY_V5, &word) == ESP_OK && load_prefs(boot_prefs, word, 5)) return true;
    if (nvs_get_u64(store, KEY_V4, &word) == ESP_OK && (word >> V4_BITS) == 0 &&
            load_prefs(boot_prefs, word, 4)) return true;
    if (nvs_get_u64(store, KEY_V3, &word) == ESP_OK && (word >> 43) == 0 &&
            load_prefs(boot_prefs, word, 3)) return true;
    if (nvs_get_u64(store, KEY_V2, &word) == ESP_OK && (word >> 40) == 0 &&
            load_prefs(boot_prefs, word, 2)) return true;

    uint32_t word_v1;
    if (nvs_get_u32(store, KEY_V1, &word_v1) == ESP_OK) {
        load_prefs(boot_prefs, (uint64_t)word_v1 | ((uint64_t)buddy_prefs_default().active_light << 32), 1);
    }
    return true;
}

void buddy_prefs_nvs_save(buddy_prefs_t prefs)
{
    esp_err_t err = nvs_set_u64(store, KEY_V5, pack_v5(prefs));
    if (err == ESP_OK) err = nvs_commit(store);
    if (err != ESP_OK) ESP_LOGW(TAG, "settings save failed: %s", esp_err_to_name(err));
}
#else
/* Quick timings always use defaults and never touch the NVS store. */
bool buddy_prefs_nvs_start(buddy_prefs_t *boot_prefs)
{
    (void)boot_prefs;
    return false;
}

void buddy_prefs_nvs_save(buddy_prefs_t prefs)
{
    (void)prefs;
}
#endif
