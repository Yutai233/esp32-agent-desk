#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "dsh_model.h"
#include "mock_source.h"

#define US(s) ((int64_t)(s) * 1000000)

static ds_notice_t state(dsh_model_t *model, int s, ds_state_t status,
                         bool counter, uint32_t bi, uint32_t dn)
{
    const ds_input_t input = {.kind = DS_FRAME_STATE, .rx_us = US(s), .state = status,
                              .has_done_counter = counter, .bridge_id = bi, .done_counter = dn};
    return dsh_model_apply(model, &input);
}

static void ping(dsh_model_t *model, int64_t us)
{
    const ds_input_t input = {.kind = DS_FRAME_PING, .rx_us = us};
    assert(dsh_model_apply(model, &input) == DS_NOTICE_NONE);
}

static void test_freshness(void)
{
    dsh_model_t model;
    dsh_model_init(&model);
    assert(dsh_model_validity(&model, 0) == DS_OFFLINE);
    ping(&model, 0);
    assert(dsh_model_validity(&model, 0) == DS_UNSYNCED);
    assert(state(&model, 1, DS_WAITING, true, 1, 12) == DS_NOTICE_WAITING);
    ping(&model, US(9));
    ping(&model, US(15));
    assert(model.last_state_us == US(1));
    assert(model.state == DS_WAITING);
    assert(dsh_model_validity(&model, US(16) - 1) == DS_FRESH);
    assert(dsh_model_validity(&model, US(16)) == DS_STALE);
    assert(dsh_model_validity(&model, US(25) - 1) == DS_STALE);
    assert(dsh_model_validity(&model, US(25)) == DS_OFFLINE);
    /* Reconnect without a prior tick, then ignore a late frame. */
    ping(&model, US(25));
    assert(dsh_model_validity(&model, US(25)) == DS_UNSYNCED);
    assert(state(&model, 23, DS_ERROR, true, 1, 20) == DS_NOTICE_NONE);
    assert(dsh_model_validity(&model, US(25)) == DS_UNSYNCED);
    assert(state(&model, 26, DS_IDLE, true, 1, 32) == DS_NOTICE_NONE);
    assert(dsh_model_validity(&model, US(26)) == DS_FRESH);
    dsh_model_tick(&model, US(36));
    assert(!model.online && !model.synced && !model.has_done_baseline);
}

static void test_counters_and_priorities(void)
{
    dsh_model_t model;
    dsh_model_init(&model);
    assert(state(&model, 0, DS_DONE, false, 0, 0) == DS_NOTICE_NONE);
    assert(state(&model, 1, DS_DONE, true, 1, 12) == DS_NOTICE_NONE);
    assert(state(&model, 2, DS_DONE, true, 1, 12) == DS_NOTICE_NONE);
    assert(state(&model, 3, DS_DONE, true, 1, 8) == DS_NOTICE_NONE);
    assert(state(&model, 4, DS_DONE, true, 1, 12) == DS_NOTICE_NONE);
    assert(state(&model, 5, DS_DONE, true, 1, 18) == DS_NOTICE_DONE);
    assert(state(&model, 6, DS_DONE, true, 2, 99) == DS_NOTICE_NONE);
    assert(state(&model, 7, DS_WAITING, true, 2, 100) == DS_NOTICE_WAITING);
    assert(state(&model, 8, DS_WAITING, true, 2, 100) == DS_NOTICE_NONE);
    assert(state(&model, 9, DS_ERROR, true, 2, 101) == DS_NOTICE_ERROR);
    assert(state(&model, 10, DS_ERROR, true, 2, 101) == DS_NOTICE_NONE);
    assert(state(&model, 11, DS_DONE, true, 2, 101) == DS_NOTICE_NONE);
}

static void test_mock(void)
{
    mock_source_t source;
    dsh_model_t model;
    const int64_t started = US(100);
    mock_source_init(&source, started);
    dsh_model_init(&model);
    unsigned notifications[4] = {0};
    int64_t local;
    for (int second = 0; second <= 110; ++second) {
        const int64_t now = started + US(second);
        ds_input_t input;
        while (mock_source_poll(&source, now, &input)) {
            assert(input.rx_us == now);
            ds_notice_t notice = dsh_model_apply(&model, &input);
            ++notifications[notice];
            const int t = second % 54;
            assert(notice == (t == 6 ? DS_NOTICE_WAITING : t == 12 ? DS_NOTICE_DONE :
                              t == 16 ? DS_NOTICE_ERROR : DS_NOTICE_NONE));
        }
        dsh_model_tick(&model, now);
        const int t = second % 54;
        assert(dsh_model_validity(&model, now) ==
               (t < 2 ? DS_UNSYNCED : t < 31 ? DS_FRESH : t < 48 ? DS_STALE : DS_OFFLINE));
        if (t == 4) assert(strcmp(model.label, "运行测试") == 0);
        if (t == 6) assert(strcmp(model.label, "核对触摸映射") == 0);
        if (second == 0) assert(!dsh_model_local_clock(&model, now, &local));
        if (second >= 2) {
            assert(dsh_model_local_clock(&model, now, &local));
            assert(local == INT64_C(1795268700) + 8 * 3600 + second);
        }
        if (t == 12) {
            assert(model.has_recent_completion);
            assert(model.recent_local_s == local);
        }
    }
    assert(notifications[DS_NOTICE_WAITING] == 2);
    assert(notifications[DS_NOTICE_DONE] == 2);
    assert(notifications[DS_NOTICE_ERROR] == 2);
}

static void test_cache(void)
{
    const int64_t epoch = INT64_C(1795268700);
    const int64_t tz = 8 * 3600;
    const ds_input_t live = {
        .kind = DS_FRAME_STATE, .rx_us = US(2), .has_host_time = true, .now_s = epoch,
        .tz_offset_s = tz, .state = DS_WORKING, .phase = DS_PHASE_THINKING, .label = "运行测试",
        .has_done_counter = true, .bridge_id = 19, .done_counter = 100,
        .has_recent_completion = true, .recent_completion_s = epoch - 8,
        .metrics = {.has_tokens = true, .tokens = 0, .currency = 1, .balance_minor = -300,
                    .token_history_mask = 0x41, .token_history = {760},
                    .balance_history_count = 2, .balance_history = {100, -300}},
    };
    dsh_model_t model;
    ds_cache_t cache;
    int64_t local;
    dsh_model_init(&model);
    dsh_model_export_cache(&model, &cache);
    assert(!dsh_model_restore_cache(&model, &cache, 0, 0));
    assert(!model.has_snapshot && !dsh_model_local_clock(&model, 0, &local));
    assert(dsh_model_ingest(&model, &live).accepted);
    dsh_model_tick(&model, US(90));
    assert(dsh_model_validity(&model, US(90)) == DS_OFFLINE && model.has_snapshot);
    assert(dsh_model_local_clock(&model, US(90), &local) && local == epoch + tz + 88);
    dsh_model_export_cache(&model, &cache);
    assert(cache.flags == (DS_CACHE_SNAPSHOT | DS_CACHE_CLOCK | DS_CACHE_STATE_TIME));
    assert(dsh_model_restore_cache(&model, &cache, US(1), 0));
    assert(model.clock_estimated && model.has_clock && model.has_snapshot && model.has_state_time);
    assert(dsh_model_validity(&model, US(1)) == DS_OFFLINE);
    assert(!model.has_done_baseline && !model.has_recent_completion);
    assert(model.state == DS_WORKING && model.phase == DS_PHASE_THINKING);
    assert(strcmp(model.label, "运行测试") == 0 && model.state_local_s == epoch + tz);
    assert(model.metrics.has_tokens && model.metrics.tokens == 0 && model.metrics.balance_minor == -300);
    assert(model.metrics.token_history_mask == 0x41 && model.metrics.token_history[0] == 760);
    assert(model.metrics.balance_history_count == 2 && model.metrics.balance_history[1] == -300);
    assert(dsh_model_local_clock(&model, US(61), &local) && local == epoch + tz + 60);
    assert(dsh_model_restore_cache(&model, &cache, US(1), epoch + 900));
    assert(!model.clock_estimated && model.state_local_s == epoch + tz);
    assert(dsh_model_local_clock(&model, US(11), &local) && local == epoch + tz + 910);

    assert(dsh_model_restore_cache(&model, &cache, US(1), 0));
    const ds_input_t time_only = {.kind = DS_FRAME_PING, .rx_us = US(3), .has_host_time = true,
                                  .now_s = epoch + 3700, .tz_offset_s = tz};
    assert(dsh_model_ingest(&model, &time_only).accepted);
    assert(!model.clock_estimated && dsh_model_validity(&model, US(3)) == DS_UNSYNCED);
    assert(model.state_local_s == epoch + tz && model.metrics.balance_minor == -300);
    assert(dsh_model_local_clock(&model, US(4), &local) && local == epoch + tz + 3701);
    assert(!dsh_model_ingest(&model, &live).accepted); /* Not a source of rollback or cache writes. */
    ds_input_t next = live;
    next.rx_us = US(4);
    next.done_counter += 9;
    strcpy(next.label, "some private title");
    ds_model_events_t events = dsh_model_ingest(&model, &next);
    assert(events.accepted && !events.ended && !events.status_changed && !events.failed);
    assert(dsh_model_task_label(next.label) == NULL);
    dsh_model_export_cache(&model, &cache);
    assert(cache.task == 0 && dsh_model_restore_cache(&model, &cache, 0, 0) && !model.label[0]);
    cache.balance_count = DS_BALANCE_HISTORY_MAX + 1;
    assert(!dsh_model_restore_cache(&model, &cache, 0, 0));

    dsh_model_init(&model);
    assert(dsh_model_ingest(&model, &time_only).accepted);
    dsh_model_export_cache(&model, &cache);
    assert(cache.flags == DS_CACHE_CLOCK);
    assert(dsh_model_restore_cache(&model, &cache, 0, 0) && model.has_clock && !model.has_snapshot);
    next.has_host_time = false;
    assert(dsh_model_ingest(&model, &next).accepted);
    assert(model.has_snapshot && !model.has_state_time);
}

static void test_approval_cue_is_not_state_or_heartbeat(void)
{
    dsh_model_t model;
    dsh_model_init(&model);
    ds_input_t cue = {.kind = DS_FRAME_APPROVAL, .rx_us = US(1)};
    assert(!dsh_model_ingest(&model, &cue).accepted);
    assert(dsh_model_validity(&model, cue.rx_us) == DS_OFFLINE);
    assert(state(&model, 2, DS_WAITING, true, 1, 8) == DS_NOTICE_WAITING);
    cue.rx_us = US(7);
    assert(!dsh_model_ingest(&model, &cue).accepted);
    assert(model.last_link_us == US(2) && model.last_state_us == US(2));
    assert(model.state == DS_WAITING && model.done_counter == 8);
}

int main(void)
{
    test_approval_cue_is_not_state_or_heartbeat();
    test_freshness();
    test_counters_and_priorities();
    test_mock();
    test_cache();
    puts("PASS: freshness, completion deduplication, mock cycles, offline cache and clock restore");
}
