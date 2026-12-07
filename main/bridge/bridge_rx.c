#include "bridge_rx.h"

#include "bridge_connection.h"
#include "bridge_protocol.h"
#include "bridge_task_queue.h"
#include "device/board_metrics.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#ifdef CONFIG_BUDDY_BRIDGE_BLE
#include "bridge_ble.h"
#include "esp_log.h"
#endif

#if defined(CONFIG_BUDDY_BRIDGE_RX_DIAGNOSTICS) && defined(CONFIG_ESP_CONSOLE_UART) && \
    CONFIG_ESP_CONSOLE_UART_NUM == 0 && !defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG)
#include <inttypes.h>
#include "esp_log.h"
#ifdef CONFIG_BUDDY_BRIDGE_USB_CAPTURE
#include <stdio.h>
#define CAPTURE_RECORD(...) do { \
    char line[160]; \
    const int size = snprintf(line, sizeof(line), __VA_ARGS__); \
    if (size > 0 && (size_t)size < sizeof(line)) { \
        (void)usb_serial_jtag_write_bytes(line, (size_t)size, 0); \
    } \
} while (0)
#else
#define CAPTURE_RECORD(...) ((void)0)
#endif
#define BRIDGE_LOG_STATS 1
static QueueHandle_t view_queue;
#endif

#define RX_QUEUE_DEPTH 16
#define USB_RX_RING_SIZE 4096
#define USB_READ_CHUNK 256
#define RX_TASK_STACK_BYTES 4096

static bridge_parser_t parser;
static bridge_task_queue_t rx_queue_memory;
static QueueHandle_t rx_queue;
#ifdef CONFIG_BUDDY_BRIDGE_BLE
static bool usb_ready;
#endif
static bridge_rx_stats_t stats;
static int64_t last_link_us = -1;
static uint32_t last_link_epoch;
static struct {
    git_push_t value;
    int64_t rx_us;
    bool pending;
} git_mailbox;
static struct {
    firmware_build_t value;
    int64_t rx_us;
    bool pending;
} fw_mailbox;
static struct {
    firmware_release_t value;
    int64_t rx_us;
    bool pending;
} release_mailbox;
static struct {
    air_quality_t value;
    int64_t rx_us;
    bool pending;
} air_mailbox;
static portMUX_TYPE rx_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    QueueHandle_t queue;
    uint32_t dropped;
    bool link_seen;
} receiver_t;

static QueueHandle_t started_queue(void)
{
    portENTER_CRITICAL(&rx_lock);
    QueueHandle_t queue = rx_queue;
    portEXIT_CRITICAL(&rx_lock);
    return queue;
}

static void enqueue(void *ctx, const ds_input_t *input)
{
    receiver_t *rx = ctx;
    if (input->kind == DS_FRAME_PING || input->kind == DS_FRAME_STATE) rx->link_seen = true;
    if (input->kind == DS_FRAME_GIT_PUSH) {
        /* Complete replaceable snapshot: never consume a DS FIFO slot. */
        portENTER_CRITICAL(&rx_lock);
        git_mailbox.value = input->git_push;
        git_mailbox.rx_us = input->rx_us;
        git_mailbox.pending = true;
        portEXIT_CRITICAL(&rx_lock);
        return;
    }
    if (input->kind == DS_FRAME_FIRMWARE_BUILD) {
        portENTER_CRITICAL(&rx_lock);
        fw_mailbox.value = input->firmware_build;
        fw_mailbox.rx_us = input->rx_us;
        fw_mailbox.pending = true;
        portEXIT_CRITICAL(&rx_lock);
        return;
    }
    if (input->kind == DS_FRAME_FIRMWARE_RELEASE) {
        portENTER_CRITICAL(&rx_lock);
        release_mailbox.value = input->firmware_release;
        release_mailbox.rx_us = input->rx_us;
        release_mailbox.pending = true;
        portEXIT_CRITICAL(&rx_lock);
        return;
    }
    if (input->kind == DS_FRAME_AIR_QUALITY) {
        portENTER_CRITICAL(&rx_lock);
        air_mailbox.value = input->air_quality;
        air_mailbox.rx_us = input->rx_us;
        air_mailbox.pending = true;
        portEXIT_CRITICAL(&rx_lock);
        return;
    }
    /* Preserve the order of queued states. Drop newest on saturation, without
     * blocking USB reads; later state/counter snapshots can catch up. */
    if (xQueueSend(rx->queue, input, 0) != pdPASS) ++rx->dropped;
}

static void rx_task(void *arg)
{
    receiver_t rx = {.queue = arg};
    uint8_t data[USB_READ_CHUNK];
    unsigned burst_bytes = 0;
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    _Static_assert(USB_READ_CHUNK >= BRIDGE_BLE_CHUNK_MAX, "BLE RX chunk too large");
    uint32_t parser_epoch = 0;
#endif
#ifdef BRIDGE_LOG_STATS
    int64_t last_report_us = 0;
    bridge_rx_stats_t reported = {0};
#endif
    bridge_parser_init(&parser);
    for (;;) {
        uint32_t epoch = 0;
#ifdef CONFIG_BUDDY_BRIDGE_BLE
        bridge_ble_service();
        epoch = bridge_ble_epoch();
        int len;
        if (epoch & 1u) {
            /* Do not let USB bytes accumulate while authenticated BLE owns RX. */
            if (usb_ready) (void)usb_serial_jtag_read_bytes(data, sizeof(data), 0);
            len = (int)bridge_ble_read(&epoch, data, pdMS_TO_TICKS(20));
        } else if (usb_ready) {
            len = usb_serial_jtag_read_bytes(data, sizeof(data), pdMS_TO_TICKS(10));
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
            len = 0;
        }
        if (epoch != bridge_ble_epoch()) len = 0;
        if (epoch != parser_epoch) {
            parser.used = 0;
            parser.discarding = false;
            parser_epoch = epoch;
        }
#else
        const int len = usb_serial_jtag_read_bytes(data, sizeof(data), pdMS_TO_TICKS(100));
#endif
        const int64_t read_us = esp_timer_get_time();
        if (len > 0) {
            rx.link_seen = false;
            bridge_parser_feed(&parser, data, (size_t)len, read_us, enqueue, &rx);
            const bridge_rx_stats_t snapshot = {
                .accepted = parser.stats.accepted,
                .invalid = parser.stats.invalid,
                .oversized = parser.stats.oversized,
                .queue_dropped = rx.dropped,
            };
            portENTER_CRITICAL(&rx_lock);
            stats = snapshot;
            if (rx.link_seen) {
                last_link_us = read_us;
                last_link_epoch = epoch;
            }
            portEXIT_CRITICAL(&rx_lock);
            burst_bytes += (unsigned)len;
        } else burst_bytes = 0;

#ifdef BRIDGE_LOG_STATS
        bridge_view_trace_t view;
        if (view_queue && xQueueReceive(view_queue, &view, 0) == pdPASS) {
            ESP_LOGI("bridge_view", "us=%" PRId64 " validity=%d state=%d phase=%d clip=%d dn=%" PRIu32,
                     view.at_us, (int)view.validity, (int)view.state, (int)view.phase, view.clip, view.done_counter);
            CAPTURE_RECORD("V,%" PRId64 ",%d,%d,%d,%d,%" PRIu32 "\n", view.at_us,
                           (int)view.validity, (int)view.state, (int)view.phase, view.clip, view.done_counter);
        }
        if (read_us - last_report_us >= INT64_C(5000000) &&
            (reported.invalid != parser.stats.invalid ||
             reported.oversized != parser.stats.oversized || reported.queue_dropped != rx.dropped)) {
            bridge_rx_get_stats(&reported);
            ESP_LOGW("bridge_rx", "accepted=%" PRIu32 " invalid=%" PRIu32
                     " oversized=%" PRIu32 " queue_dropped=%" PRIu32,
                     reported.accepted, reported.invalid, reported.oversized, reported.queue_dropped);
            CAPTURE_RECORD("R,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "\n",
                           reported.accepted, reported.invalid, reported.oversized, reported.queue_dropped);
            last_report_us = read_us;
        }
#ifdef CONFIG_BUDDY_BOARD_METRICS
        buddy_board_metrics_t metrics;
        if (buddy_board_metrics_poll(read_us, &metrics)) {
            ESP_LOGI("board_metrics", "us=%" PRId64 " internal=%u min=%u max_dma=%u cpu0=%u/1000 cpu1=%u/1000",
                     read_us, metrics.free_internal, metrics.min_internal, metrics.largest_dma,
                     metrics.load0_permille, metrics.load1_permille);
            CAPTURE_RECORD("M,%" PRId64 ",%u,%u,%u,%u,%u\n", read_us, metrics.free_internal,
                           metrics.min_internal, metrics.largest_dma, metrics.load0_permille, metrics.load1_permille);
        }
#endif
#endif
        /* Leave time for idle/watchdog even if a host continuously floods USB. */
        if (burst_bytes >= USB_RX_RING_SIZE) {
            vTaskDelay(1);
            burst_bytes = 0;
        }
    }
}

esp_err_t bridge_rx_start(void)
{
    if (started_queue()) return ESP_OK;
    /* Only the parser and UI tasks use this queue. Keep the USB ISR ring in DRAM. */
    QueueHandle_t queue = bridge_task_queue_create(&rx_queue_memory, RX_QUEUE_DEPTH, sizeof(ds_input_t));
    if (!queue) return ESP_ERR_NO_MEM;
    usb_serial_jtag_driver_config_t config = {.rx_buffer_size = USB_RX_RING_SIZE, .tx_buffer_size = 256};
    const esp_err_t err = usb_serial_jtag_driver_install(&config);
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    usb_ready = err == ESP_OK;
    if (!usb_ready) ESP_LOGW("bridge_rx", "USB RX unavailable: %s", esp_err_to_name(err));
#else
    if (err != ESP_OK) {
        bridge_task_queue_delete(&rx_queue_memory, queue);
        return err;
    }
#endif
#ifdef BRIDGE_LOG_STATS
    view_queue = xQueueCreate(8, sizeof(bridge_view_trace_t));
#endif
    if (xTaskCreate(rx_task, "bridge_rx", RX_TASK_STACK_BYTES, queue, tskIDLE_PRIORITY + 1,
                    NULL) != pdPASS) {
#ifdef BRIDGE_LOG_STATS
        if (view_queue) vQueueDelete(view_queue);
        view_queue = NULL;
#endif
        if (err == ESP_OK) usb_serial_jtag_driver_uninstall();
        bridge_task_queue_delete(&rx_queue_memory, queue);
        return ESP_ERR_NO_MEM;
    }
    /* A successful queue remains valid for the lifetime of the firmware. */
    portENTER_CRITICAL(&rx_lock);
    rx_queue = queue;
    portEXIT_CRITICAL(&rx_lock);
    return ESP_OK;
}

bool bridge_rx_pop(ds_input_t *out)
{
    QueueHandle_t queue = started_queue();
    if (!queue) return false;
    if (xQueueReceive(queue, out, 0) == pdPASS) return true;
    portENTER_CRITICAL(&rx_lock);
    const bool pending = git_mailbox.pending || fw_mailbox.pending || release_mailbox.pending || air_mailbox.pending;
    if (git_mailbox.pending) {
        *out = (ds_input_t){.kind = DS_FRAME_GIT_PUSH, .rx_us = git_mailbox.rx_us, .git_push = git_mailbox.value};
        git_mailbox.pending = false;
    } else if (fw_mailbox.pending) {
        *out = (ds_input_t){.kind = DS_FRAME_FIRMWARE_BUILD, .rx_us = fw_mailbox.rx_us,
                            .firmware_build = fw_mailbox.value};
        fw_mailbox.pending = false;
    } else if (release_mailbox.pending) {
        *out = (ds_input_t){.kind = DS_FRAME_FIRMWARE_RELEASE, .rx_us = release_mailbox.rx_us,
                            .firmware_release = release_mailbox.value};
        release_mailbox.pending = false;
    } else if (air_mailbox.pending) {
        *out = (ds_input_t){.kind = DS_FRAME_AIR_QUALITY, .rx_us = air_mailbox.rx_us,
                            .air_quality = air_mailbox.value};
        air_mailbox.pending = false;
    }
    portEXIT_CRITICAL(&rx_lock);
    return pending;
}

void bridge_rx_get_stats(bridge_rx_stats_t *out)
{
    portENTER_CRITICAL(&rx_lock);
    *out = stats;
    portEXIT_CRITICAL(&rx_lock);
}

buddy_connection_status_t buddy_connection_status(int64_t now_us)
{
    buddy_connection_status_t status = {0};
    portENTER_CRITICAL(&rx_lock);
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    const uint32_t epoch = bridge_ble_epoch();
#else
    const uint32_t epoch = 0;
#endif
    const bool online = last_link_epoch == epoch && last_link_us >= 0 &&
                        now_us >= last_link_us && now_us - last_link_us < DSH_LINK_TTL_US;
    portEXIT_CRITICAL(&rx_lock);
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    bridge_ble_status(now_us, &status);
    if (epoch != bridge_ble_epoch()) return status;
#endif
    if (online) status.transport = (epoch & 1u) ? BUDDY_TRANSPORT_BLE : BUDDY_TRANSPORT_USB;
    return status;
}

bool buddy_connection_request(buddy_connection_action_t action)
{
#ifdef CONFIG_BUDDY_BRIDGE_BLE
    return bridge_ble_request(action);
#else
    (void)action;
    return false;
#endif
}

void bridge_rx_trace_view(const bridge_view_trace_t *trace)
{
#ifdef BRIDGE_LOG_STATS
    if (view_queue) (void)xQueueSend(view_queue, trace, 0);
#else
    (void)trace;
#endif
}
