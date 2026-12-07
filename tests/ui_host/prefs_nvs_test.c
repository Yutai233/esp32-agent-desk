/* Keep checks enabled even if the host build has NDEBUG. */
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "prefs_nvs.h"
#include "nvs_flash.h"

enum { V6_SLOT_OFFSET = 8, V6_COUNT_OFFSET = 9, V6_CARDS_OFFSET = 10, V6_RECORD_SIZE = 12 };
static const char *const legacy_keys[] = {"display_v1", "display_v2", "display_v3", "display_v4", "prefs_v5"};
static unsigned legacy_mask, blob_writes, commits;
static uint64_t legacy_words[5];
static uint8_t blob[V6_RECORD_SIZE + 1];
static size_t blob_size;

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
    for (unsigned i = 1; i < sizeof(legacy_keys) / sizeof(legacy_keys[0]); ++i) {
        if (strcmp(key, legacy_keys[i]) == 0 && (legacy_mask & (1u << i))) {
            *value = legacy_words[i];
            return ESP_OK;
        }
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    assert(handle == 1 && strcmp(key, legacy_keys[0]) == 0);
    if (!(legacy_mask & 1u)) return ESP_ERR_NVS_NOT_FOUND;
    *value = (uint32_t)legacy_words[0];
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *length)
{
    assert(handle == 1 && strcmp(key, "prefs_v6") == 0);
    if (blob_size == 0) return ESP_ERR_NVS_NOT_FOUND;
    if (*length < blob_size) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(value, blob, blob_size);
    *length = blob_size;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    assert(handle == 1 && strcmp(key, "prefs_v6") == 0);
    assert(length == V6_RECORD_SIZE && blob_writes == commits);
    memcpy(blob, value, length);
    blob_size = length;
    ++blob_writes;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == 1 && blob_writes == commits + 1);
    ++commits;
    return ESP_OK;
}

static void assert_prefs_equal(buddy_prefs_t actual, buddy_prefs_t expected)
{
    assert(actual.standby_light == expected.standby_light && actual.active_light == expected.active_light);
    assert(actual.idle_seconds == expected.idle_seconds && actual.off_seconds == expected.off_seconds);
    assert(actual.auto_rotate == expected.auto_rotate && actual.rotation_degrees == expected.rotation_degrees);
    assert(memcmp(actual.home_cards, expected.home_cards, sizeof(actual.home_cards)) == 0);
    assert(memcmp(actual.sound_volume, expected.sound_volume, sizeof(actual.sound_volume)) == 0);
    assert(actual.stack_slot == expected.stack_slot && actual.stack_count == expected.stack_count);
    assert(memcmp(actual.stack_cards, expected.stack_cards, sizeof(actual.stack_cards)) == 0);
}

static buddy_prefs_t load(void)
{
    buddy_prefs_t prefs = buddy_prefs_default();
    assert(buddy_prefs_nvs_start(&prefs));
    assert(buddy_prefs_valid(prefs));
    return prefs;
}

static void test_stack(void)
{
    const buddy_prefs_t defaults = buddy_prefs_default();
    buddy_prefs_t prefs = defaults;
    assert(buddy_prefs_valid(prefs));
    assert(prefs.stack_slot == BUDDY_STACK_NONE && prefs.stack_count == 0);
    assert(prefs.stack_cards[0] == 0 && prefs.stack_cards[1] == 0);
    for (unsigned slot = 0; slot < BUDDY_HOME_SLOT_COUNT; ++slot) {
        assert(buddy_home_slot_count(&prefs, slot) == 1);
        assert(buddy_home_slot_card(&prefs, slot, 0) == defaults.home_cards[slot]);
        assert(buddy_home_slot_card(&prefs, slot, 1) == BUDDY_CARD_COUNT);
    }
    assert(buddy_home_slot_count(&prefs, BUDDY_STACK_NONE) == 0);
    assert(buddy_home_slot_card(&prefs, BUDDY_STACK_NONE, 0) == BUDDY_CARD_COUNT);
    assert(!buddy_home_stack_add(&prefs, BUDDY_STACK_NONE, BUDDY_CARD_BALANCE));
    assert(!buddy_home_stack_add(&prefs, 0, BUDDY_CARD_COUNT));
    assert(!buddy_home_stack_add(&prefs, 0, BUDDY_CARD_GIT));
    assert(!buddy_home_stack_remove(&prefs, 0, 0));
    assert_prefs_equal(prefs, defaults);

    assert(buddy_home_stack_add(&prefs, 0, BUDDY_CARD_BALANCE));
    assert(buddy_home_slot_count(&prefs, 0) == 2 && buddy_home_slot_count(&prefs, 2) == 1);
    assert(!buddy_home_stack_add(&prefs, 0, BUDDY_CARD_BALANCE));
    assert(!buddy_home_stack_add(&prefs, 1, BUDDY_CARD_TOKENS));
    assert(buddy_home_stack_add(&prefs, 0, BUDDY_CARD_TOKENS));
    const buddy_prefs_t stacked = prefs;
    assert(!buddy_home_stack_add(&prefs, 0, BUDDY_CARD_AIR_QUALITY));
    assert(!buddy_home_card_assign(&prefs, 0, BUDDY_CARD_BALANCE));
    assert(!buddy_home_card_assign(&prefs, 2, BUDDY_CARD_TOKENS));
    assert(!buddy_home_stack_move(&prefs, 0, 0, -1) && !buddy_home_stack_move(&prefs, 0, 2, 1));
    assert(!buddy_home_stack_move(&prefs, 0, 1, 0) && !buddy_home_stack_move(&prefs, 0, 0, 2));
    assert(!buddy_home_stack_move(&prefs, 0, 3, -1) && !buddy_home_stack_move(&prefs, 1, 0, 1));
    assert(!buddy_home_stack_remove(&prefs, 0, 3) && !buddy_home_stack_remove(&prefs, 1, 0));
    assert_prefs_equal(prefs, stacked);

    assert(buddy_home_stack_move(&prefs, 0, 1, -1));
    assert(prefs.home_cards[0] == BUDDY_CARD_BALANCE && buddy_home_slot_card(&prefs, 0, 1) == BUDDY_CARD_PC);
    assert(buddy_home_stack_move(&prefs, 0, 1, 1));
    assert(buddy_home_slot_card(&prefs, 0, 1) == BUDDY_CARD_TOKENS);
    assert(buddy_home_slot_card(&prefs, 0, 2) == BUDDY_CARD_PC && buddy_prefs_valid(prefs));
    assert(buddy_home_card_assign(&prefs, 1, BUDDY_CARD_BALANCE));
    assert(prefs.home_cards[0] == BUDDY_CARD_HEADSET && prefs.home_cards[1] == BUDDY_CARD_BALANCE);
    assert(prefs.stack_slot == 0 && prefs.stack_count == 2);
    assert(buddy_home_slot_card(&prefs, 0, 1) == BUDDY_CARD_TOKENS);
    assert(buddy_home_slot_card(&prefs, 0, 2) == BUDDY_CARD_PC);
    assert(buddy_home_card_assign(&prefs, 2, BUDDY_CARD_AIR_QUALITY));
    assert(!buddy_home_card_assign(&prefs, 2, BUDDY_CARD_AIR_QUALITY));

    assert(buddy_home_stack_remove(&prefs, 0, 0));
    assert(prefs.home_cards[0] == BUDDY_CARD_TOKENS && prefs.stack_count == 1 && prefs.stack_slot == 0);
    assert(buddy_home_slot_card(&prefs, 0, 1) == BUDDY_CARD_PC && buddy_prefs_valid(prefs));
    assert(buddy_home_stack_remove(&prefs, 0, 1));
    assert(prefs.home_cards[0] == BUDDY_CARD_TOKENS && buddy_home_slot_count(&prefs, 0) == 1);
    assert(prefs.stack_slot == BUDDY_STACK_NONE && prefs.stack_count == 0);
    assert(prefs.stack_cards[0] == 0 && prefs.stack_cards[1] == 0 && buddy_prefs_valid(prefs));
    assert(buddy_home_stack_add(&prefs, 2, BUDDY_CARD_GIT));
    assert(buddy_home_stack_remove(&prefs, 2, 0));
    assert(prefs.home_cards[2] == BUDDY_CARD_GIT && prefs.stack_slot == BUDDY_STACK_NONE);

    buddy_prefs_t invalid = stacked;
    invalid.stack_count = BUDDY_STACK_EXTRA_MAX + 1;
    assert(!buddy_prefs_valid(invalid));
    invalid = stacked;
    invalid.stack_slot = BUDDY_STACK_NONE;
    assert(!buddy_prefs_valid(invalid));
    invalid = defaults;
    invalid.stack_slot = 0;
    assert(!buddy_prefs_valid(invalid));
    invalid = stacked;
    invalid.stack_cards[0] = stacked.home_cards[2];
    assert(!buddy_prefs_valid(invalid));
    invalid.stack_cards[0] = stacked.stack_cards[1];
    assert(!buddy_prefs_valid(invalid));
    invalid.stack_cards[0] = BUDDY_CARD_COUNT;
    assert(!buddy_prefs_valid(invalid));
    invalid = stacked;
    invalid.stack_count = 1; /* Extra tail is required to be canonical. */
    assert(!buddy_prefs_valid(invalid));
}

static void test_nvs(void)
{
    const buddy_prefs_t defaults = buddy_prefs_default();
    assert_prefs_equal(load(), defaults);
    legacy_words[0] = UINT64_C(30) | (UINT64_C(120) << 8) | (UINT64_C(600) << 16);
    legacy_words[1] = legacy_words[0] | (UINT64_C(70) << 32);
    legacy_words[2] = legacy_words[1] | (UINT64_C(3) << 40);
    legacy_words[3] = legacy_words[2] | (UINT64_C(4) << 43) | (UINT64_C(1) << 46) | (UINT64_C(3) << 49);
    legacy_words[4] = legacy_words[3] | (UINT64_C(7) << 56) | (UINT64_C(10) << 60);

    buddy_prefs_t expected = defaults, expected_v4;
    for (unsigned i = 0; i < 5; ++i) {
        legacy_mask |= 1u << i; /* The newest valid legacy key wins. */
        if (i == 0) {
            expected.standby_light = 30;
            expected.idle_seconds = 120;
            expected.off_seconds = 600;
        } else if (i == 1) {
            expected.active_light = 70;
        } else if (i == 2) {
            expected.auto_rotate = false;
            expected.rotation_degrees = 270;
        } else if (i == 3) {
            expected.home_cards[0] = BUDDY_CARD_TOKENS;
            expected.home_cards[1] = BUDDY_CARD_HEADSET;
            expected.home_cards[2] = BUDDY_CARD_BALANCE;
            expected_v4 = expected;
        } else {
            expected.sound_volume[BUDDY_SOUND_APPROVAL] = 0;
            expected.sound_volume[BUDDY_SOUND_FINISHED] = 70;
            expected.sound_volume[BUDDY_SOUND_TICK] = 100;
        }
        const buddy_prefs_t migrated = load();
        assert_prefs_equal(migrated, expected);
        assert(commits == i && blob_writes == i); /* Loading doesn't rewrite legacy flash. */
        buddy_prefs_nvs_save(migrated);
        assert(commits == i + 1 && blob_writes == i + 1);
        const unsigned with_legacy = legacy_mask;
        legacy_mask = 0;
        assert_prefs_equal(load(), expected); /* V6 is complete, no older key required. */
        legacy_mask = with_legacy;
        blob_size = 0;
    }
    const buddy_prefs_t expected_v5 = expected;
    assert(buddy_home_stack_add(&expected, 2, BUDDY_CARD_AIR_QUALITY));
    assert(buddy_home_stack_add(&expected, 2, BUDDY_CARD_PC));
    assert(buddy_home_stack_move(&expected, 2, 1, -1));
    buddy_prefs_nvs_save(expected);
    assert(blob_writes == 6 && commits == 6);
    assert(blob[V6_SLOT_OFFSET] == 2 && blob[V6_COUNT_OFFSET] == 2);
    assert(blob[V6_CARDS_OFFSET] == BUDDY_CARD_BALANCE && blob[V6_CARDS_OFFSET + 1] == BUDDY_CARD_PC);
    assert_prefs_equal(load(), expected); /* V6 takes precedence over intact V5. */

    blob_size = V6_RECORD_SIZE - 1;
    assert_prefs_equal(load(), expected_v5);
    blob_size = V6_RECORD_SIZE + 1;
    assert_prefs_equal(load(), expected_v5);
    blob_size = V6_RECORD_SIZE;
    blob[V6_CARDS_OFFSET] = expected.home_cards[0]; /* Duplicate across slots invalidates the whole blob. */
    assert_prefs_equal(load(), expected_v5);
    legacy_words[4] |= UINT64_C(15) << 60; /* An invalid V5 volume falls back to V4. */
    assert_prefs_equal(load(), expected_v4);

    assert(buddy_home_stack_remove(&expected, 2, 2));
    buddy_prefs_nvs_save(expected);
    assert(blob_writes == 7 && commits == 7);
    assert(blob[V6_SLOT_OFFSET] == 2 && blob[V6_COUNT_OFFSET] == 1 && blob[V6_CARDS_OFFSET + 1] == 0);
    assert_prefs_equal(load(), expected);

    assert(buddy_home_stack_remove(&expected, 2, 1));
    buddy_prefs_nvs_save(expected);
    assert(blob_writes == 8 && commits == 8);
    assert(blob[V6_SLOT_OFFSET] == BUDDY_STACK_NONE && blob[V6_COUNT_OFFSET] == 0);
    assert(blob[V6_CARDS_OFFSET] == 0 && blob[V6_CARDS_OFFSET + 1] == 0);
    assert_prefs_equal(load(), expected);
}

static void test_wooden_fish_nvs(void)
{
    legacy_mask = blob_writes = commits = 0;
    blob_size = 0;
    const buddy_prefs_t defaults = buddy_prefs_default();
    buddy_prefs_t prefs = load();
    assert_prefs_equal(prefs, defaults);

    assert(buddy_home_card_assign(&prefs, 2, BUDDY_CARD_WOODEN_FISH));
    buddy_prefs_nvs_save(prefs);
    assert(blob_writes == 1 && commits == 1);
    /* Slot 3 starts at bit 49 of the V6 word. Fish uses appended, stable ID 6. */
    assert(((blob[6] >> 1) & 7u) == 6);
    assert_prefs_equal(load(), prefs);

    prefs = defaults;
    assert(buddy_home_stack_add(&prefs, 1, BUDDY_CARD_BALANCE));
    assert(buddy_home_stack_add(&prefs, 1, BUDDY_CARD_WOODEN_FISH));
    buddy_prefs_nvs_save(prefs);
    assert(blob_writes == 2 && commits == 2);
    assert(blob[V6_SLOT_OFFSET] == 1 && blob[V6_COUNT_OFFSET] == 2);
    assert(blob[V6_CARDS_OFFSET] == BUDDY_CARD_BALANCE && blob[V6_CARDS_OFFSET + 1] == 6);
    const buddy_prefs_t restored = load();
    assert_prefs_equal(restored, prefs);
    assert(buddy_home_slot_card(&restored, 1, 2) == BUDDY_CARD_WOODEN_FISH);
}

int main(void)
{
    test_stack();
    test_nvs();
    test_wooden_fish_nvs();
    return 0;
}
