#pragma once

#include "pc_model.h"

#define PC_HISTORY_SLOTS 60
#define PC_HISTORY_STEP_US INT64_C(5000000)

typedef struct {
    pc_readings_t readings;
    uint8_t break_before;
} pc_history_sample_t;

typedef struct {
    /* tag == 0 means unused; otherwise it is the monotonic time bucket + 1. */
    struct {
        uint32_t tag;
        pc_history_sample_t sample;
    } slots[PC_HISTORY_SLOTS];
    int64_t last_rx_us;
    uint32_t revision;
} pc_history_t;

/* Add only actual frame fields, not a timer's copy of the last reading. */
void pc_history_ingest(pc_history_t *history, const pc_update_t *update, int64_t rx_us);
pc_history_sample_t pc_history_read(const pc_history_t *history, int64_t bucket);
