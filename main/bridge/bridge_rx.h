#pragma once

#include "dsh_model.h"
#include "esp_err.h"

typedef struct {
    uint32_t accepted;
    uint32_t invalid;
    uint32_t oversized;
    uint32_t queue_dropped;
} bridge_rx_stats_t;

/* Call from the single app startup thread. The RX task owns the parser. */
esp_err_t bridge_rx_start(void);
/* One nonblocking FIFO read. Safe before startup; false if no item is queued. */
bool bridge_rx_pop(ds_input_t *out);
/* Cumulative, wrapping counters; accepted includes queue_dropped. */
void bridge_rx_get_stats(bridge_rx_stats_t *out);

/* Optional masked UART diagnostics; producer is LVGL, consumer is USB RX. */
typedef struct {
    int64_t at_us;
    ds_validity_t validity;
    ds_state_t state;
    ds_phase_t phase;
    int clip;                  /* -1 if not on the home page. */
    uint32_t done_counter;
} bridge_view_trace_t;
void bridge_rx_trace_view(const bridge_view_trace_t *trace);
