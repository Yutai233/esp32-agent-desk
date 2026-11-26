#pragma once

#include "dsh_model.h"

/* Startup runs after the preferences backend has initialized NVS. All
 * subsequent flash I/O and wall-clock adjustment happen in the device task. */
void buddy_dsh_cache_start(bool storage_ready);
void buddy_dsh_cache_poll(void);
void buddy_dsh_cache_restore(dsh_model_t *model, int64_t now_us);
bool buddy_dsh_cache_enqueue(const dsh_model_t *model, bool new_host_time, bool final_checkpoint);
