#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#include "wooden_fish_counter.h"

#define DAY UINT32_C(20794)
#define LOCAL_MIDNIGHT ((int64_t)DAY * INT64_C(86400))
#define NEXT_MIDNIGHT (LOCAL_MIDNIGHT + INT64_C(86400))

struct fake_store {
    uint32_t day, count;
    unsigned attempts;
    bool failed;
};

static bool save(void *ctx, uint32_t day, uint32_t count)
{
    struct fake_store *store = ctx;
    ++store->attempts;
    if (store->failed) return false;
    store->day = day;
    store->count = count;
    return true;
}

static void boot(wooden_fish_counter_t *counter, struct fake_store *store)
{
    wooden_fish_counter_init_with_store(counter, store->day, store->count, save, store);
}

static void burst_and_reboot(void)
{
    wooden_fish_counter_t counter;
    struct fake_store store = {0};
    boot(&counter, &store);
    for (uint32_t i = 0; i < 1000; ++i) {
        assert(wooden_fish_counter_knock(&counter, i, LOCAL_MIDNIGHT) == i + 1);
    }
    const int64_t due = WOODEN_FISH_SAVE_INTERVAL_US;
    assert(wooden_fish_counter_tick(&counter, due - 1, LOCAL_MIDNIGHT) == 1000);
    assert(wooden_fish_counter_knock(&counter, due, LOCAL_MIDNIGHT) == 1001);
    assert(store.attempts == 0); /* Even a knock after the deadline never saves. */
    assert(wooden_fish_counter_tick(&counter, due, LOCAL_MIDNIGHT) == 1001);
    assert(store.attempts == 1 && store.day == DAY && store.count == 1001);

    assert(wooden_fish_counter_knock(&counter, due + 1, LOCAL_MIDNIGHT) == 1002);
    boot(&counter, &store); /* Power loss before the next checkpoint. */
    assert(wooden_fish_counter_count(&counter) == 0); /* Date not verified yet. */
    assert(wooden_fish_counter_tick(&counter, 0, LOCAL_MIDNIGHT + 60) == 1001);
    assert(wooden_fish_counter_tick(&counter, due * 3, LOCAL_MIDNIGHT + 90) == 1001);
    assert(store.attempts == 1); /* No write for an unchanged restored value. */
}

static void local_rollover(void)
{
    wooden_fish_counter_t counter;
    struct fake_store store = {.day = DAY, .count = 7};
    boot(&counter, &store);
    /* UTC is still 15:59:59 -> 16:00:00 on the same day across UTC+8 midnight. */
    const int64_t tz_offset_s = 8 * INT64_C(3600);
    const int64_t utc_s = NEXT_MIDNIGHT - tz_offset_s;
    assert(wooden_fish_counter_tick(&counter, 0, utc_s - 1 + tz_offset_s) == 7);
    assert(wooden_fish_counter_knock(&counter, 1, utc_s - 1 + tz_offset_s) == 8);
    assert(wooden_fish_counter_tick(&counter, 2, utc_s + tz_offset_s) == 0);
    assert(wooden_fish_counter_tick(&counter, WOODEN_FISH_SAVE_INTERVAL_US + 2, NEXT_MIDNIGHT + 10) == 0);
    assert(store.attempts == 0); /* No write just to erase an expired day. */

    boot(&counter, &store);
    assert(wooden_fish_counter_tick(&counter, 0, NEXT_MIDNIGHT) == 0);
    assert(wooden_fish_counter_tick(&counter, 1, NEXT_MIDNIGHT - 1) == 7); /* Local clock correction. */
    assert(wooden_fish_counter_knock(&counter, 2, NEXT_MIDNIGHT) == 1); /* No intervening tick. */
    assert(wooden_fish_counter_tick(&counter, WOODEN_FISH_SAVE_INTERVAL_US + 2, NEXT_MIDNIGHT + 10) == 1);
    assert(store.attempts == 1 && store.day == DAY + 1 && store.count == 1);
}

static void unsynchronized_clock(void)
{
    wooden_fish_counter_t counter;
    struct fake_store store = {.day = DAY, .count = 4};
    const int64_t late = WOODEN_FISH_SAVE_INTERVAL_US * 3;
    boot(&counter, &store);
    assert(wooden_fish_counter_tick(&counter, 0, WOODEN_FISH_CLOCK_UNSET) == 0);
    assert(wooden_fish_counter_knock(&counter, 1, WOODEN_FISH_CLOCK_UNSET) == 1);
    assert(wooden_fish_counter_knock(&counter, 2, WOODEN_FISH_CLOCK_UNSET) == 2);
    assert(wooden_fish_counter_tick(&counter, late, WOODEN_FISH_CLOCK_UNSET) == 2);
    assert(store.attempts == 0);
    assert(wooden_fish_counter_tick(&counter, late, LOCAL_MIDNIGHT) == 6);
    const int64_t due = late + WOODEN_FISH_SAVE_INTERVAL_US;
    assert(wooden_fish_counter_tick(&counter, due - 1, LOCAL_MIDNIGHT + 9) == 6);
    assert(wooden_fish_counter_tick(&counter, due, WOODEN_FISH_CLOCK_UNSET) == 6);
    assert(store.attempts == 0);
    assert(wooden_fish_counter_tick(&counter, due + 1, LOCAL_MIDNIGHT + 10) == 6);
    assert(store.attempts == 1 && store.day == DAY && store.count == 6);

    boot(&counter, &store);
    assert(wooden_fish_counter_knock(&counter, 0, WOODEN_FISH_CLOCK_UNSET) == 1);
    assert(wooden_fish_counter_knock(&counter, 1, NEXT_MIDNIGHT) == 2);
    assert(wooden_fish_counter_tick(&counter, late, NEXT_MIDNIGHT + 30) == 2);
    assert(store.attempts == 2 && store.day == DAY + 1 && store.count == 2);
}

static void write_failure_and_saturation(void)
{
    wooden_fish_counter_t counter;
    struct fake_store store = {.day = DAY, .count = UINT32_MAX - 1, .failed = true};
    boot(&counter, &store);
    assert(wooden_fish_counter_knock(&counter, 0, LOCAL_MIDNIGHT) == UINT32_MAX);
    const int64_t due = WOODEN_FISH_SAVE_INTERVAL_US;
    const int64_t retry = due + WOODEN_FISH_RETRY_INTERVAL_US;
    assert(wooden_fish_counter_tick(&counter, due, LOCAL_MIDNIGHT + 10) == UINT32_MAX);
    assert(store.attempts == 1 && store.count == UINT32_MAX - 1);
    assert(wooden_fish_counter_knock(&counter, due + 1, LOCAL_MIDNIGHT + 10) == UINT32_MAX);
    assert(wooden_fish_counter_tick(&counter, retry - 1, LOCAL_MIDNIGHT + 69) == UINT32_MAX);
    assert(store.attempts == 1);
    store.failed = false;
    assert(wooden_fish_counter_tick(&counter, retry, LOCAL_MIDNIGHT + 70) == UINT32_MAX);
    assert(store.attempts == 2 && store.count == UINT32_MAX);
    assert(wooden_fish_counter_knock(&counter, retry + 1, LOCAL_MIDNIGHT + 70) == UINT32_MAX);
    assert(wooden_fish_counter_tick(&counter, retry + due + 1, LOCAL_MIDNIGHT + 80) == UINT32_MAX);
    assert(store.attempts == 2);
}

int main(void)
{
    wooden_fish_counter_t ram;
    wooden_fish_counter_init(&ram);
    assert(wooden_fish_counter_count(&ram) == 0);
    assert(wooden_fish_counter_knock(&ram, 0, LOCAL_MIDNIGHT) == 1);
    assert(wooden_fish_counter_tick(&ram, WOODEN_FISH_SAVE_INTERVAL_US, LOCAL_MIDNIGHT + 10) == 1);
    burst_and_reboot();
    local_rollover();
    unsynchronized_clock();
    write_failure_and_saturation();
    puts("PASS: wooden fish coalescing, reboot, local midnight, undated merge, retries and saturation");
    return 0;
}
