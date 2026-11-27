#include <assert.h>
#include <string.h>
#include "prefs_nvs.h"
#include "nvs_flash.h"

static bool has_v5;
static uint64_t v4_word, v5_word;
static unsigned commits;

esp_err_t nvs_flash_init(void) { return ESP_OK; }

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(strcmp(name, "buddy") == 0 && mode == NVS_READWRITE);
    *out = 1;
    return ESP_OK;
}

esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value)
{
    assert(handle == 1);
    if (strcmp(key, "display_v4") == 0) *value = v4_word;
    else if (strcmp(key, "prefs_v5") == 0 && has_v5) *value = v5_word;
    else return ESP_ERR_NVS_NOT_FOUND;
    return ESP_OK;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    (void)handle;
    (void)key;
    (void)value;
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value)
{
    assert(handle == 1 && strcmp(key, "prefs_v5") == 0);
    v5_word = value;
    has_v5 = true;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == 1);
    ++commits;
    return ESP_OK;
}

int main(void)
{
    const buddy_prefs_t defaults = buddy_prefs_default();
    const uint8_t cards[] = {BUDDY_CARD_TOKENS, BUDDY_CARD_HEADSET, BUDDY_CARD_BALANCE};
    /* A V4 word with nondefault display settings and card order. */
    v4_word = UINT64_C(30) | (UINT64_C(120) << 8) | (UINT64_C(600) << 16) | (UINT64_C(70) << 32) |
              (UINT64_C(3) << 40) | (UINT64_C(4) << 43) | (UINT64_C(1) << 46) | (UINT64_C(3) << 49);
    buddy_prefs_t prefs = defaults;
    assert(buddy_prefs_nvs_start(&prefs));
    assert(prefs.active_light == 70 && prefs.standby_light == 30 && prefs.idle_seconds == 120 && prefs.off_seconds == 600);
    assert(!prefs.auto_rotate && prefs.rotation_degrees == 270 && memcmp(prefs.home_cards, cards, sizeof(cards)) == 0);
    assert(memcmp(prefs.sound_volume, defaults.sound_volume, sizeof(prefs.sound_volume)) == 0 && commits == 0);

    prefs.sound_volume[BUDDY_SOUND_APPROVAL] = 0;
    prefs.sound_volume[BUDDY_SOUND_FINISHED] = 70;
    prefs.sound_volume[BUDDY_SOUND_TICK] = 100;
    assert(buddy_prefs_valid(prefs));
    buddy_prefs_nvs_save(prefs);
    assert(commits == 1 && v5_word == (v4_word | (UINT64_C(7) << 56) | (UINT64_C(10) << 60)));
    buddy_prefs_t rebooted = defaults;
    assert(buddy_prefs_nvs_start(&rebooted));
    assert(memcmp(rebooted.sound_volume, prefs.sound_volume, sizeof(prefs.sound_volume)) == 0);
    assert(rebooted.rotation_degrees == 270 && memcmp(rebooted.home_cards, cards, sizeof(cards)) == 0);

    prefs.sound_volume[BUDDY_SOUND_TICK] = 95;
    assert(!buddy_prefs_valid(prefs));
    v5_word |= UINT64_C(15) << 60; /* Out-of-range detent falls back to intact V4 settings. */
    rebooted = defaults;
    assert(buddy_prefs_nvs_start(&rebooted));
    assert(rebooted.active_light == 70 && memcmp(rebooted.sound_volume, defaults.sound_volume, sizeof(prefs.sound_volume)) == 0);
    return 0;
}
