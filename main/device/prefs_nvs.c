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
static const char *KEY_V6 = "prefs_v6";
static nvs_handle_t store;

enum {
    CARD_SHIFT = 43, CARD_BITS = 3, V4_BITS = CARD_SHIFT + CARD_BITS * BUDDY_HOME_SLOT_COUNT,
    VOLUME_BITS = 4, V5_BITS = V4_BITS + VOLUME_BITS * BUDDY_SOUND_COUNT,
    V6_STACK_SLOT = 8, V6_STACK_COUNT, V6_STACK_CARDS, V6_SIZE = 12,
};
_Static_assert(BUDDY_CARD_COUNT <= (1u << CARD_BITS) && V5_BITS <= V6_STACK_SLOT * 8 &&
               BUDDY_VOLUME_MAX / BUDDY_VOLUME_STEP < (1u << VOLUME_BITS) &&
               V6_STACK_CARDS + BUDDY_STACK_EXTRA_MAX == V6_SIZE, "NVS layout overflow");

/* The V6 blob stores the V5 word in little-endian order, followed by the
 * stack slot, extra count, and two extra card IDs (one byte each). */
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

static buddy_prefs_t unpack_prefs(uint64_t word, unsigned version)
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
    return saved;
}

static bool persistent_prefs_valid(buddy_prefs_t prefs)
{
    return buddy_prefs_valid(prefs) && prefs.idle_seconds != 5 && prefs.off_seconds != 10;
}

static bool use_prefs(buddy_prefs_t *out, buddy_prefs_t saved)
{
    if (!persistent_prefs_valid(saved)) return false;
    *out = saved;
    return true;
}

static bool load_v6(buddy_prefs_t *out)
{
    uint8_t record[V6_SIZE];
    size_t size = sizeof(record);
    if (nvs_get_blob(store, KEY_V6, record, &size) != ESP_OK || size != sizeof(record)) return false;

    uint64_t word = 0;
    for (unsigned i = 0; i < V6_STACK_SLOT; ++i) word |= (uint64_t)record[i] << (8 * i);
    buddy_prefs_t saved = unpack_prefs(word, 5);
    saved.stack_slot = record[V6_STACK_SLOT];
    saved.stack_count = record[V6_STACK_COUNT];
    for (unsigned i = 0; i < BUDDY_STACK_EXTRA_MAX; ++i) saved.stack_cards[i] = record[V6_STACK_CARDS + i];
    return use_prefs(out, saved);
}

bool buddy_prefs_nvs_start(buddy_prefs_t *boot_prefs)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("buddy", NVS_READWRITE, &store);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "settings storage unavailable: %s", esp_err_to_name(err));
        return false;
    }

    if (load_v6(boot_prefs)) return true;

    /* Read legacy keys in descending order; the next save writes only V6. */
    uint64_t word;
    if (nvs_get_u64(store, KEY_V5, &word) == ESP_OK && use_prefs(boot_prefs, unpack_prefs(word, 5))) return true;
    if (nvs_get_u64(store, KEY_V4, &word) == ESP_OK && (word >> V4_BITS) == 0 &&
            use_prefs(boot_prefs, unpack_prefs(word, 4))) return true;
    if (nvs_get_u64(store, KEY_V3, &word) == ESP_OK && (word >> 43) == 0 &&
            use_prefs(boot_prefs, unpack_prefs(word, 3))) return true;
    if (nvs_get_u64(store, KEY_V2, &word) == ESP_OK && (word >> 40) == 0 &&
            use_prefs(boot_prefs, unpack_prefs(word, 2))) return true;

    uint32_t word_v1;
    if (nvs_get_u32(store, KEY_V1, &word_v1) == ESP_OK) {
        word = (uint64_t)word_v1 | ((uint64_t)buddy_prefs_default().active_light << 32);
        use_prefs(boot_prefs, unpack_prefs(word, 1));
    }
    return true;
}

void buddy_prefs_nvs_save(buddy_prefs_t prefs)
{
    if (!persistent_prefs_valid(prefs)) return;

    uint8_t record[V6_SIZE];
    const uint64_t word = pack_v5(prefs);
    for (unsigned i = 0; i < V6_STACK_SLOT; ++i) record[i] = (uint8_t)(word >> (8 * i));
    record[V6_STACK_SLOT] = prefs.stack_slot;
    record[V6_STACK_COUNT] = prefs.stack_count;
    for (unsigned i = 0; i < BUDDY_STACK_EXTRA_MAX; ++i) record[V6_STACK_CARDS + i] = prefs.stack_cards[i];

    esp_err_t err = nvs_set_blob(store, KEY_V6, record, sizeof(record));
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
