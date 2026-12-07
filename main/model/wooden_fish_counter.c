#include "wooden_fish_counter.h"

#include <stddef.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* Like the existing clock cache, don't use real saved data in demo or
 * quick-sleep fixture builds. Host builds need no SDK headers or NVS stubs. */
#if defined(ESP_PLATFORM) && !defined(CONFIG_BUDDY_QUICK_SLEEP) && !defined(CONFIG_BUDDY_DEMO_SOURCE)
#include "esp_log.h"
#include "nvs.h"
#define WOODEN_FISH_NVS

static const char *TAG = "buddy_woodfish";
static const char *NVS_NAMESPACE = "buddy";
static const char *NVS_KEY = "woodfish_v1";

static bool save_nvs(void *ctx, uint32_t day, uint32_t count)
{
    (void)ctx;
    nvs_handle_t store;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &store);
    if (err == ESP_OK) {
        /* Single typed NVS entry: a reset can't mix the date and count. */
        err = nvs_set_u64(store, NVS_KEY, ((uint64_t)day << 32) | count);
        if (err == ESP_OK) err = nvs_commit(store);
        nvs_close(store);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "counter save failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}
#endif

void wooden_fish_counter_init(wooden_fish_counter_t *counter)
{
#ifdef WOODEN_FISH_NVS
    uint64_t word = 0;
    nvs_handle_t store;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &store);
    if (err == ESP_OK) {
        err = nvs_get_u64(store, NVS_KEY, &word);
        nvs_close(store);
    }
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
        wooden_fish_counter_init_with_store(counter, (uint32_t)(word >> 32), (uint32_t)word, save_nvs, NULL);
        return;
    }
    ESP_LOGW(TAG, "counter storage unavailable: %s", esp_err_to_name(err));
#endif
    wooden_fish_counter_init_with_store(counter, 0, 0, NULL, NULL);
}

void wooden_fish_counter_init_with_store(wooden_fish_counter_t *counter,
    uint32_t saved_day, uint32_t saved_count, wooden_fish_counter_save_fn save, void *ctx)
{
    *counter = (wooden_fish_counter_t){
        .save = save, .save_ctx = ctx, .saved_day = saved_day, .saved_count = saved_count,
        .retry_since_us = -1,
    };
}

static uint32_t saturating_add(uint32_t a, uint32_t b)
{
    return UINT32_MAX - a < b ? UINT32_MAX : a + b;
}

static uint32_t saved_for_day(const wooden_fish_counter_t *counter)
{
    return counter->day == counter->saved_day ? counter->saved_count : 0;
}

static void add_knocks(wooden_fish_counter_t *counter, int64_t now_us, uint32_t count)
{
    if (counter->count == saved_for_day(counter)) counter->dirty_since_us = now_us;
    counter->count = saturating_add(counter->count, count);
}

static bool update_day(wooden_fish_counter_t *counter, int64_t now_us, int64_t local_s)
{
    /* Same date boundaries as decoding the already-local seconds as UTC.
     * Negative/out-of-range times are undated, not a day to persist. */
    if (local_s < 0) return false;
    const int64_t day = local_s / INT64_C(86400);
    if (day > UINT32_MAX) return false;
    if (!counter->has_day || counter->day != (uint32_t)day) {
        counter->has_day = true;
        counter->day = (uint32_t)day;
        counter->count = saved_for_day(counter);
    }
    if (counter->undated) {
        add_knocks(counter, now_us, counter->undated);
        counter->undated = 0;
    }
    return true;
}

uint32_t wooden_fish_counter_knock(wooden_fish_counter_t *counter, int64_t now_us, int64_t local_s)
{
    if (update_day(counter, now_us, local_s)) add_knocks(counter, now_us, 1);
    else counter->undated = saturating_add(counter->undated, 1);
    return wooden_fish_counter_count(counter);
}

static bool elapsed(int64_t now_us, int64_t since_us, int64_t interval_us)
{
    return now_us >= since_us && now_us - since_us >= interval_us;
}

uint32_t wooden_fish_counter_tick(wooden_fish_counter_t *counter, int64_t now_us, int64_t local_s)
{
    if (update_day(counter, now_us, local_s) && counter->save &&
        counter->count != saved_for_day(counter) &&
        elapsed(now_us, counter->dirty_since_us, WOODEN_FISH_SAVE_INTERVAL_US) &&
        (counter->retry_since_us < 0 || elapsed(now_us, counter->retry_since_us, WOODEN_FISH_RETRY_INTERVAL_US))) {
        if (counter->save(counter->save_ctx, counter->day, counter->count)) {
            counter->saved_day = counter->day;
            counter->saved_count = counter->count;
            counter->retry_since_us = -1;
        } else {
            counter->retry_since_us = now_us;
        }
    }
    return wooden_fish_counter_count(counter);
}

uint32_t wooden_fish_counter_count(const wooden_fish_counter_t *counter)
{
    return saturating_add(counter->count, counter->undated);
}
