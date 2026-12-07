#include "dsh_cache_nvs.h"

#include "sdkconfig.h"

#if !defined(CONFIG_BUDDY_QUICK_SLEEP) && !defined(CONFIG_BUDDY_DEMO_SOURCE)
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "nvs.h"

#define SECOND_US INT64_C(1000000)
#define SAVE_ONLINE_US (5 * 60 * SECOND_US)
#define SAVE_FINAL_US (60 * SECOND_US)
#define SAVE_RETRY_US (60 * SECOND_US)
#define RTC_MIN_EPOCH INT64_C(946684800)  /* 2000-01-01 */
#define RTC_MAX_EPOCH INT64_C(4102444800) /* 2100-01-01, exclusive */
#define CACHE_SECTIONS (DS_CACHE_CLOCK | DS_CACHE_SNAPSHOT)

static const char *TAG = "buddy_dsh_cache";
static const char *KEY = "dsh_cache_v1";

typedef struct {
    int64_t epoch_s;
    int64_t rx_us;
} rtc_anchor_t;

typedef struct {
    ds_cache_t cache;
    uint32_t checkpoint_sequence;
    bool fresh;
} cache_update_t;

static nvs_handle_t store;
static QueueHandle_t cache_queue, rtc_queue;
static ds_cache_t boot_cache; /* Immutable after startup; read by the UI. */
static rtc_anchor_t boot_rtc; /* Read before BLE and UI consume internal RAM. */
static bool seen_host_time;   /* UI task only. */
static uint32_t checkpoint_sequence; /* UI task only. */
static bool rtc_synchronized, rtc_error_logged; /* Device task only. */
static ds_cache_t saved;
static bool pending_valid;
static cache_update_t pending;
static uint32_t handled_checkpoint_sequence;
static int64_t last_commit_us;
static int64_t retry_after_us;

static bool plausible_rtc(int64_t epoch_s)
{
    return epoch_s >= RTC_MIN_EPOCH && epoch_s < RTC_MAX_EPOCH;
}

void buddy_dsh_cache_start(bool storage_ready)
{
    /* The first wall-clock read lazily allocates Newlib's time mutex in
     * internal RAM. Do this before the BLE stack and LVGL build the UI. */
    boot_rtc.rx_us = esp_timer_get_time();
    boot_rtc.epoch_s = (int64_t)time(NULL);
    rtc_queue = xQueueCreate(1, sizeof(rtc_anchor_t));
    if (!rtc_queue) ESP_LOGW(TAG, "RTC synchronization unavailable");
    if (!storage_ready) return;

    esp_err_t err = nvs_open("buddy_dsh", NVS_READWRITE, &store);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DSH cache unavailable: %s", esp_err_to_name(err));
        return;
    }
    size_t length = sizeof(boot_cache);
    err = nvs_get_blob(store, KEY, &boot_cache, &length);
    dsh_model_t validated;
    if (err != ESP_OK || length != sizeof(boot_cache) ||
        !dsh_model_restore_cache(&validated, &boot_cache, 0, 0)) {
        boot_cache = (ds_cache_t){0};
        if (err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW(TAG, "invalid or unreadable DSH cache ignored");
    } else {
        saved = boot_cache;
        /* Treat a retained record as just written; only newly available
         * sections bypass this cooldown. Reboot loops should not wear NVS. */
        last_commit_us = esp_timer_get_time();
    }
    cache_queue = xQueueCreate(1, sizeof(cache_update_t));
    if (!cache_queue) {
        nvs_close(store);
        ESP_LOGW(TAG, "DSH cache writes unavailable");
    }
}

void buddy_dsh_cache_restore(dsh_model_t *model, int64_t now_us)
{
    if (!boot_cache.flags) return;
    /* A power-on reset leaves the RTC in 1970. Advance a valid boot reading
     * with monotonic time; allow one second of rounding behind the checkpoint. */
    int64_t retained = 0;
    if (plausible_rtc(boot_rtc.epoch_s) && now_us >= boot_rtc.rx_us) {
        const int64_t rtc = boot_rtc.epoch_s + (now_us - boot_rtc.rx_us) / SECOND_US;
        if (plausible_rtc(rtc) && rtc >= boot_cache.clock_epoch_s - 1) {
            retained = rtc < boot_cache.clock_epoch_s ? boot_cache.clock_epoch_s : rtc;
        }
    }
    (void)dsh_model_restore_cache(model, &boot_cache, now_us, retained);
}

bool buddy_dsh_cache_enqueue(const dsh_model_t *model, bool new_host_time, bool final_checkpoint)
{
    bool queued = false;
    if (new_host_time && model->has_clock && !model->clock_estimated) {
        seen_host_time = true;
        if (rtc_queue && plausible_rtc(model->clock_epoch_s)) {
            const rtc_anchor_t anchor = {.epoch_s = model->clock_epoch_s, .rx_us = model->clock_rx_us};
            queued = xQueueOverwrite(rtc_queue, &anchor) == pdPASS;
        }
    }
    if (!cache_queue) return queued;

    if (final_checkpoint) ++checkpoint_sequence;
    cache_update_t update = {
        .checkpoint_sequence = checkpoint_sequence,
        .fresh = !final_checkpoint && dsh_model_validity(model, esp_timer_get_time()) == DS_FRESH,
    };
    dsh_model_export_cache(model, &update.cache);
    if (!seen_host_time) {
        /* A warm restore rebases the in-RAM clock, but without a real host
         * source do not replace the last actual host anchor on flash. */
        update.cache.flags = (update.cache.flags & ~DS_CACHE_CLOCK) | (boot_cache.flags & DS_CACHE_CLOCK);
        update.cache.clock_epoch_s = boot_cache.clock_epoch_s;
        update.cache.tz_offset_s = boot_cache.tz_offset_s;
    }
    if (update.cache.flags & CACHE_SECTIONS) {
        queued = (xQueueOverwrite(cache_queue, &update) == pdPASS) || queued;
    }
    return queued;
}

static void sync_rtc(void)
{
    rtc_anchor_t anchor;
    if (!rtc_queue || xQueueReceive(rtc_queue, &anchor, 0) != pdTRUE) return;
    const int64_t elapsed_us = esp_timer_get_time() - anchor.rx_us;
    if (elapsed_us < 0) return;
    const int64_t target_s = anchor.epoch_s + elapsed_us / SECOND_US;
    if (!plausible_rtc(target_s)) return;
    const int64_t now_s = (int64_t)time(NULL);
    /* Host stamps are whole seconds, so avoid rephasing the RTC for jitter
     * at second boundaries. A real host-time jump reanchors it. */
    if (rtc_synchronized && plausible_rtc(now_s) &&
        now_s >= target_s - 1 && now_s <= target_s + 1) return;
    const struct timeval target = {.tv_sec = (time_t)target_s, .tv_usec = (suseconds_t)(elapsed_us % SECOND_US)};
    if (settimeofday(&target, NULL) == 0) {
        rtc_synchronized = true;
        rtc_error_logged = false;
    } else if (!rtc_error_logged) {
        rtc_error_logged = true;
        ESP_LOGW(TAG, "RTC synchronization failed");
    }
}

void buddy_dsh_cache_poll(void)
{
    sync_rtc();
    if (!cache_queue) return;
    if (xQueueReceive(cache_queue, &pending, 0) == pdTRUE) {
        pending_valid = memcmp(&pending.cache, &saved, sizeof(saved)) != 0;
        if (pending.fresh || !pending_valid) handled_checkpoint_sequence = pending.checkpoint_sequence;
    }
    if (!pending_valid) return;

    const int64_t now = esp_timer_get_time();
    if (now < retry_after_us) return;
    const bool first_section = (pending.cache.flags & CACHE_SECTIONS & ~saved.flags) != 0;
    const bool final = pending.checkpoint_sequence != handled_checkpoint_sequence;
    if (!first_section && now - last_commit_us < (final ? SAVE_FINAL_US : SAVE_ONLINE_US)) return;

    esp_err_t err = nvs_set_blob(store, KEY, &pending.cache, sizeof(pending.cache));
    if (err == ESP_OK) err = nvs_commit(store);
    if (err == ESP_OK) {
        saved = pending.cache;
        pending_valid = false;
        handled_checkpoint_sequence = pending.checkpoint_sequence;
        last_commit_us = esp_timer_get_time();
        retry_after_us = 0;
    } else {
        retry_after_us = esp_timer_get_time() + SAVE_RETRY_US;
        ESP_LOGW(TAG, "DSH cache write failed: %s", esp_err_to_name(err));
    }
}
#else
void buddy_dsh_cache_start(bool storage_ready) { (void)storage_ready; }
void buddy_dsh_cache_poll(void) {}
void buddy_dsh_cache_restore(dsh_model_t *model, int64_t now_us) { (void)model; (void)now_us; }
bool buddy_dsh_cache_enqueue(const dsh_model_t *model, bool new_host_time, bool final_checkpoint)
{
    (void)model;
    (void)new_host_time;
    (void)final_checkpoint;
    return false;
}
#endif
