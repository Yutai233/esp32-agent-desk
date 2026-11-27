#pragma once

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* The bridge queues are task-only. Keep FreeRTOS list/lock state in internal
 * RAM for the scheduler, but put the message storage in PSRAM. */
typedef struct {
    StaticQueue_t control;
    uint8_t *storage;
} bridge_task_queue_t;

static inline QueueHandle_t bridge_task_queue_create(bridge_task_queue_t *queue,
                                                      UBaseType_t length, UBaseType_t item_size)
{
    queue->storage = heap_caps_malloc((size_t)length * item_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!queue->storage) return NULL;
    QueueHandle_t handle = xQueueCreateStatic(length, item_size, queue->storage, &queue->control);
    if (!handle) {
        heap_caps_free(queue->storage);
        queue->storage = NULL;
    }
    return handle;
}

static inline void bridge_task_queue_delete(bridge_task_queue_t *queue, QueueHandle_t handle)
{
    vQueueDelete(handle);
    heap_caps_free(queue->storage);
    queue->storage = NULL;
}
