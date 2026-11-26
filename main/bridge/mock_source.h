#pragma once

#include "dsh_model.h"

#define MOCK_CYCLE_US INT64_C(54000000)

typedef struct {
    int64_t started_us;
    int64_t cycle;
    unsigned step;
} mock_source_t;

void mock_source_init(mock_source_t *source, int64_t now_us);
/* Emit at most one frame per call; the UI drains a bounded batch each tick. */
bool mock_source_poll(mock_source_t *source, int64_t now_us, ds_input_t *input);
