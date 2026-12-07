#pragma once

#include <stdbool.h>
#include <stdint.h>

/* local_s is Unix seconds with the device's local offset already applied.
 * Supply UNSET if dsh_model_local_clock() fails or the clock is estimated
 * from a cached timestamp with no running RTC at reboot. An offline link
 * does not by itself invalidate a previously synchronized running clock. */
#define WOODEN_FISH_CLOCK_UNSET INT64_MIN
#define WOODEN_FISH_SAVE_INTERVAL_US INT64_C(10000000)
#define WOODEN_FISH_RETRY_INTERVAL_US INT64_C(60000000)

/* Persist one day/count pair together. Return true only on success. */
typedef bool (*wooden_fish_counter_save_fn)(void *ctx, uint32_t day, uint32_t count);

/* Caller-owned, single-task state; use the functions below to access it. */
typedef struct {
    wooden_fish_counter_save_fn save;
    void *save_ctx;
    int64_t dirty_since_us;
    int64_t retry_since_us;
    uint32_t saved_day, saved_count;
    uint32_t day, count, undated;
    bool has_day;
} wooden_fish_counter_t;

/* ESP: call after the device initializes NVS. Host, demo and quick-sleep
 * builds start a RAM-only counter. */
void wooden_fish_counter_init(wooden_fish_counter_t *counter);

/* Alternate storage for host tests or callers with their own adapter.
 * saved_day is local epoch days; saved_count == 0 means no saved record. */
void wooden_fish_counter_init_with_store(wooden_fish_counter_t *counter,
    uint32_t saved_day, uint32_t saved_count, wooden_fish_counter_save_fn save, void *ctx);

/* Use nonnegative monotonic uptime in microseconds. Knock never writes flash;
 * it returns the updated visible value and checks the date before incrementing. */
uint32_t wooden_fish_counter_knock(wooden_fish_counter_t *counter, int64_t now_us, int64_t local_s);

/* Call periodically (e.g. once per second), even while the card is hidden.
 * Does rollover and may synchronously commit a single dirty NVS record
 * 10 s after the first unsaved dated knock; failures retry after 60 s.
 * Power loss can discard unsaved knocks; there is no previous-day history.
 * No network I/O. Returns the visible count after the date check. */
uint32_t wooden_fish_counter_tick(wooden_fish_counter_t *counter, int64_t now_us, int64_t local_s);

/* RAM-only view; undated knocks are provisional until a trustworthy date is
 * available. A persisted count is restored only after a matching date. */
uint32_t wooden_fish_counter_count(const wooden_fish_counter_t *counter);
