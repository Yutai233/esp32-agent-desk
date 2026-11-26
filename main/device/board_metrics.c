#include "board_metrics.h"

#ifdef CONFIG_BUDDY_BOARD_METRICS
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SAMPLE_US INT64_C(5000000)
#define INTERNAL (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

static uint32_t idle_for_core(unsigned core)
{
    if (core >= configNUMBER_OF_CORES) return 0;
    return ulTaskGetIdleRunTimeCounterForCore((BaseType_t)core);
}

static unsigned busy_per_mille(uint32_t idle_delta, uint32_t elapsed)
{
    if (idle_delta >= elapsed) return 0;
    return (1000U * (uint64_t)(elapsed - idle_delta) + elapsed / 2) / elapsed;
}

bool buddy_board_metrics_poll(int64_t now_us, buddy_board_metrics_t *out)
{
    static int64_t previous_us;
    static uint32_t previous_idle[2];
    const int64_t elapsed = now_us - previous_us;
    if (previous_us && elapsed < SAMPLE_US) return false;
    const bool ready = previous_us != 0 && now_us <= UINT32_MAX && elapsed <= UINT32_MAX;
    for (unsigned core = 0; core < 2; ++core) {
        const uint32_t idle = idle_for_core(core);
        if (ready) {
            const unsigned load = core < configNUMBER_OF_CORES ?
                busy_per_mille(idle - previous_idle[core], (uint32_t)elapsed) : 0;
            if (core == 0) out->load0_permille = load;
            else out->load1_permille = load;
        }
        previous_idle[core] = idle;
    }
    previous_us = now_us;
    if (!ready) return false;
    out->free_internal = heap_caps_get_free_size(INTERNAL);
    out->min_internal = heap_caps_get_minimum_free_size(INTERNAL);
    out->largest_dma = heap_caps_get_largest_free_block(INTERNAL | MALLOC_CAP_DMA);
    return true;
}
#endif
