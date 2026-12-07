#include "device.h"
#include "device/dsh_cache_nvs.h"
#include "device/orientation.h"
#include "device/power_axp2101.h"
#include "device/prefs_nvs.h"

#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { POWER_MS = 2000, ORIENTATION_MAX_AGE_MS = 150 };

/* Each enable cycle has its own generation so a result from before a lock,
 * screen-off, or wake can never rotate the new view. */
typedef struct {
    uint32_t generation;
    bool enabled;
} orientation_command_t;

typedef struct {
    uint32_t generation;
    uint32_t sampled_ms;
    uint16_t degrees;
    bool stable;
} orientation_result_t;

static QueueHandle_t power_queue, prefs_queue, orientation_commands, orientation_results;
static TaskHandle_t device_task;
static buddy_prefs_t boot_prefs;
static bool prefs_writable;
/* Only the UI task reads/writes requested_orientation after startup. */
static orientation_command_t requested_orientation;

static uint32_t time_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void worker(void *arg)
{
    (void)arg;
    orientation_command_t command = {0};
    uint32_t last_power_ms = time_ms() - POWER_MS;
    uint32_t last_orientation_ms = 0;
    for (;;) {
        orientation_command_t update;
        if (xQueueReceive(orientation_commands, &update, 0) == pdTRUE) {
            /* Even if disable+enable coalesced in the mailbox, start a fresh
             * sensor policy for the new generation. */
            buddy_orientation_set_enabled(false);
            command = update;
            last_orientation_ms = time_ms() - BUDDY_ORIENTATION_POLL_MS;
            buddy_orientation_set_enabled(command.enabled);
        }

        buddy_prefs_t prefs;
        if (xQueueReceive(prefs_queue, &prefs, 0) == pdTRUE && prefs_writable) {
            buddy_prefs_nvs_save(prefs);
        }
        buddy_dsh_cache_poll();

        uint32_t now = time_ms();
        if (now - last_power_ms >= POWER_MS) {
            last_power_ms = now;
            const buddy_power_t power = buddy_axp2101_read();
            xQueueOverwrite(power_queue, &power);
        }

        now = time_ms();
        if (command.enabled && now - last_orientation_ms >= BUDDY_ORIENTATION_POLL_MS) {
            last_orientation_ms = now;
            orientation_result_t result = {.generation = command.generation, .sampled_ms = now};
            result.stable = buddy_orientation_poll(now, &result.degrees);
            xQueueOverwrite(orientation_results, &result);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(command.enabled ? BUDDY_ORIENTATION_POLL_MS : POWER_MS));
    }
}

void buddy_device_start(void)
{
    boot_prefs = buddy_prefs_default();
    prefs_writable = buddy_prefs_nvs_start(&boot_prefs);
    buddy_dsh_cache_start(prefs_writable);
    buddy_axp2101_start();
    power_queue = xQueueCreate(1, sizeof(buddy_power_t));
    prefs_queue = xQueueCreate(1, sizeof(buddy_prefs_t));
    orientation_commands = xQueueCreate(1, sizeof(orientation_command_t));
    orientation_results = xQueueCreate(1, sizeof(orientation_result_t));
    if (!power_queue || !prefs_queue || !orientation_commands || !orientation_results ||
            xTaskCreate(worker, "buddy_device", 4096, NULL, 2, &device_task) != pdPASS) {
        ESP_LOGW("buddy_device", "device worker unavailable");
        if (power_queue) vQueueDelete(power_queue);
        if (prefs_queue) vQueueDelete(prefs_queue);
        if (orientation_commands) vQueueDelete(orientation_commands);
        if (orientation_results) vQueueDelete(orientation_results);
        power_queue = prefs_queue = orientation_commands = orientation_results = NULL;
        device_task = NULL;
    }
}

buddy_power_t buddy_device_power(void)
{
    buddy_power_t power = {.percent = -1};
    if (power_queue) xQueuePeek(power_queue, &power, 0);
    return power;
}

firmware_identity_t buddy_device_firmware_identity(void)
{
    firmware_identity_t id = {0};
    const esp_app_desc_t *app = esp_app_get_description();
    memcpy(id.sha, app->app_elf_sha256, sizeof(id.sha));
    /* ESP-IDF's descriptor supplies the running image's version, not the host's. */
    const size_t n = strnlen(app->version, sizeof(app->version));
    if (n < sizeof(id.version)) memcpy(id.version, app->version, n);
    for (unsigned i = 0; i < sizeof(id.sha); ++i) id.has_sha |= id.sha[i] != 0;
    id.has_mac = esp_efuse_mac_get_default(id.mac) == ESP_OK;
    return id;
}

buddy_prefs_t buddy_device_prefs(void)
{
    return boot_prefs;
}

void buddy_device_save(buddy_prefs_t prefs)
{
    if (prefs_writable && device_task && buddy_prefs_valid(prefs)) {
        xQueueOverwrite(prefs_queue, &prefs);
        xTaskNotifyGive(device_task);
    }
}

void buddy_device_dsh_cache_restore(dsh_model_t *model, int64_t now_us)
{
    buddy_dsh_cache_restore(model, now_us);
}

void buddy_device_dsh_cache_update(const dsh_model_t *model, bool new_host_time, bool final_checkpoint)
{
    if (device_task && buddy_dsh_cache_enqueue(model, new_host_time, final_checkpoint)) {
        xTaskNotifyGive(device_task);
    }
}

void buddy_device_orientation_enable(bool enabled)
{
    if (!device_task || requested_orientation.enabled == enabled) return;
    requested_orientation.enabled = enabled;
    ++requested_orientation.generation;
    xQueueOverwrite(orientation_commands, &requested_orientation);
    xTaskNotifyGive(device_task);
}

bool buddy_device_orientation_angle(uint16_t *degrees)
{
    orientation_result_t result;
    if (!degrees || !requested_orientation.enabled || !orientation_results ||
            xQueuePeek(orientation_results, &result, 0) != pdTRUE ||
            result.generation != requested_orientation.generation || !result.stable ||
            time_ms() - result.sampled_ms > ORIENTATION_MAX_AGE_MS) return false;
    *degrees = result.degrees;
    return true;
}
