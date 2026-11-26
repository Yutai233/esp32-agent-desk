#pragma once

#include "sdkconfig.h"

#ifdef CONFIG_BUDDY_BOARD_METRICS
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned free_internal;
    unsigned min_internal;
    unsigned largest_dma;
    unsigned load0_permille;
    unsigned load1_permille;
} buddy_board_metrics_t;

/* Called by a single diagnostics task. No heap allocation. */
bool buddy_board_metrics_poll(int64_t now_us, buddy_board_metrics_t *out);
#endif
