#include "dsh_model.h"

#include <string.h>

#define CACHE_EPOCH_MAX INT64_C(253402300799)
#define CACHE_RTC_MIN INT64_C(946684800) /* 2000-01-01; unsynchronized ESP RTC starts in 1970. */
#define CACHE_TZ_MAX 86400

_Static_assert(sizeof(ds_cache_t) == 232, "NVS v1 cache layout changed");

/* Fixed display vocabulary; the on-flash format stores only its index + 1.
 * Append new labels to keep existing indices stable. */
static const char *const task_labels[] = {
    "运行测试", "执行命令", "读取文件", "修改文件", "搜索资料", "运行工具",
    "等待确认", "等待回答", "执行出错", "思考中", "压缩上下文", "核对触摸映射",
};

static uint8_t task_id(const char *text)
{
    for (size_t i = 0; i < sizeof(task_labels) / sizeof(*task_labels); ++i) {
        if (strcmp(text, task_labels[i]) == 0) return (uint8_t)(i + 1);
    }
    return 0;
}

const char *dsh_model_task_label(const char *text)
{
    const uint8_t id = task_id(text);
    return id ? task_labels[id - 1] : NULL;
}

void dsh_model_export_cache(const dsh_model_t *model, ds_cache_t *cache)
{
    *cache = (ds_cache_t){0};
    if (model->has_clock) {
        cache->flags |= DS_CACHE_CLOCK;
        cache->clock_epoch_s = model->clock_epoch_s;
        cache->tz_offset_s = model->tz_offset_s;
    }
    if (!model->has_snapshot) return;
    cache->flags |= DS_CACHE_SNAPSHOT;
    if (model->has_state_time) {
        cache->flags |= DS_CACHE_STATE_TIME;
        cache->state_local_s = model->state_local_s;
    }
    cache->state = (uint8_t)model->state;
    cache->phase = (uint8_t)model->phase;
    cache->task = task_id(model->label);
    const ds_metrics_t *m = &model->metrics;
    cache->has_tokens = m->has_tokens;
    cache->tokens = m->tokens;
    cache->currency = m->currency;
    cache->balance_minor = m->balance_minor;
    cache->token_mask = m->token_history_mask;
    cache->balance_count = m->balance_history_count;
    memcpy(cache->token_history, m->token_history, sizeof(cache->token_history));
    memcpy(cache->balance_history, m->balance_history, sizeof(cache->balance_history));
}

static bool cache_valid(const ds_cache_t *cache)
{
    const uint8_t flags = cache->flags;
    if (!(flags & (DS_CACHE_SNAPSHOT | DS_CACHE_CLOCK)) ||
        (flags & ~(DS_CACHE_SNAPSHOT | DS_CACHE_CLOCK | DS_CACHE_STATE_TIME))) return false;
    if ((flags & DS_CACHE_CLOCK) &&
        (cache->clock_epoch_s < 0 || cache->clock_epoch_s > CACHE_EPOCH_MAX ||
         cache->tz_offset_s < -CACHE_TZ_MAX || cache->tz_offset_s > CACHE_TZ_MAX)) return false;
    if ((flags & DS_CACHE_STATE_TIME) && (!(flags & DS_CACHE_SNAPSHOT) ||
         cache->state_local_s < -CACHE_TZ_MAX || cache->state_local_s > CACHE_EPOCH_MAX + CACHE_TZ_MAX)) return false;
    if (!(flags & DS_CACHE_SNAPSHOT)) return true;
    if (cache->state > DS_DONE || cache->phase > DS_PHASE_COMPACTING ||
        cache->task > sizeof(task_labels) / sizeof(*task_labels) ||
        cache->has_tokens > 1 || cache->currency > 2 || cache->token_mask >= (1u << DS_TOKEN_HISTORY_DAYS) ||
        cache->balance_count > DS_BALANCE_HISTORY_MAX ||
        cache->tokens < 0 || cache->tokens > DS_METRIC_MAX_TOKENS ||
        cache->balance_minor < -DS_METRIC_MAX_MINOR || cache->balance_minor > DS_METRIC_MAX_MINOR) return false;
    for (unsigned i = 0; i < DS_TOKEN_HISTORY_DAYS; ++i) {
        if ((cache->token_mask & (1u << i)) &&
            (cache->token_history[i] < 0 || cache->token_history[i] > DS_METRIC_MAX_TOKENS)) return false;
    }
    for (unsigned i = 0; i < cache->balance_count; ++i) {
        if (cache->balance_history[i] < -DS_METRIC_MAX_MINOR || cache->balance_history[i] > DS_METRIC_MAX_MINOR) return false;
    }
    return true;
}

bool dsh_model_restore_cache(dsh_model_t *model, const ds_cache_t *cache,
                             int64_t now_us, int64_t rtc_epoch_s)
{
    if (!cache_valid(cache)) return false;
    dsh_model_init(model);
    if (cache->flags & DS_CACHE_CLOCK) {
        const bool rtc_valid = rtc_epoch_s >= CACHE_RTC_MIN && rtc_epoch_s <= CACHE_EPOCH_MAX;
        model->has_clock = true;
        model->clock_estimated = !rtc_valid;
        model->clock_epoch_s = rtc_valid ? rtc_epoch_s : cache->clock_epoch_s;
        model->clock_rx_us = now_us;
        model->tz_offset_s = cache->tz_offset_s;
    }
    if (cache->flags & DS_CACHE_SNAPSHOT) {
        model->has_snapshot = true;
        model->state = (ds_state_t)cache->state;
        model->phase = (ds_phase_t)cache->phase;
        if (cache->task) strcpy(model->label, task_labels[cache->task - 1]);
        model->has_state_time = (cache->flags & DS_CACHE_STATE_TIME) != 0;
        model->state_local_s = cache->state_local_s;
        ds_metrics_t *m = &model->metrics;
        m->has_tokens = cache->has_tokens != 0;
        m->tokens = cache->tokens;
        m->currency = cache->currency;
        m->balance_minor = cache->balance_minor;
        m->token_history_mask = cache->token_mask;
        m->balance_history_count = cache->balance_count;
        memcpy(m->token_history, cache->token_history, sizeof(m->token_history));
        memcpy(m->balance_history, cache->balance_history, sizeof(m->balance_history));
    }
    return true;
}

bool dsh_model_local_clock(const dsh_model_t *model, int64_t now_us, int64_t *local_s)
{
    if (!model->has_clock || now_us < model->clock_rx_us) return false;
    *local_s = model->clock_epoch_s + model->tz_offset_s + (now_us - model->clock_rx_us) / 1000000;
    return true;
}

void dsh_model_init(dsh_model_t *model)
{
    *model = (dsh_model_t){0};
}

ds_validity_t dsh_model_validity(const dsh_model_t *model, int64_t now_us)
{
    if (!model->online || now_us - model->last_link_us >= DSH_LINK_TTL_US) return DS_OFFLINE;
    if (!model->synced) return DS_UNSYNCED;
    if (now_us - model->last_state_us >= DSH_STATE_TTL_US) return DS_STALE;
    return DS_FRESH;
}

void dsh_model_tick(dsh_model_t *model, int64_t now_us)
{
    if (dsh_model_validity(model, now_us) != DS_OFFLINE) return;
    model->online = false;
    model->synced = false;
    model->has_done_baseline = false;
    /* Detail can still show the last snapshot and its timestamp while offline. */
    model->has_recent_completion = false;
}

ds_model_events_t dsh_model_ingest(dsh_model_t *model, const ds_input_t *input)
{
    ds_model_events_t events = {0};
    if (input->rx_us < model->last_link_us ||
        (input->kind != DS_FRAME_PING && input->kind != DS_FRAME_STATE) ||
        (input->kind == DS_FRAME_STATE && (unsigned)input->state > DS_DONE)) return events;

    /* Judge gaps at arrival, even when old and new frames share one UI tick. */
    const ds_validity_t previous = dsh_model_validity(model, input->rx_us);
    const ds_state_t old_state = model->state;
    const ds_phase_t old_phase = model->phase;
    const bool instance_changed = input->kind == DS_FRAME_STATE && input->has_done_counter &&
                                  model->has_done_baseline && input->bridge_id != model->bridge_id;
    events.reset = (model->online && previous == DS_OFFLINE) ||
                   (previous == DS_STALE && input->kind == DS_FRAME_STATE) || instance_changed;
    dsh_model_tick(model, input->rx_us);
    events.accepted = true;
    model->online = true;
    model->last_link_us = input->rx_us;
    if (input->has_host_time) {
        model->has_clock = true;
        model->clock_estimated = false;
        model->clock_epoch_s = input->now_s;
        model->clock_rx_us = input->rx_us;
        model->tz_offset_s = input->tz_offset_s;
    }
    if (input->kind == DS_FRAME_PING) return events;

    model->synced = true;
    model->has_snapshot = true;
    model->last_state_us = input->rx_us;
    model->metrics = input->metrics; /* Snapshots replace; omission means unavailable. */
    model->state = input->state;
    model->phase = input->state == DS_WORKING && (unsigned)input->phase <= DS_PHASE_COMPACTING ?
                   input->phase : DS_PHASE_UNKNOWN;
    events.status_changed = previous == DS_FRESH && !instance_changed &&
                            (old_state != model->state || old_phase != model->phase);
    memcpy(model->label, input->label, sizeof(model->label));
    model->label[sizeof(model->label) - 1] = '\0';
    model->has_state_time = !model->clock_estimated &&
                            dsh_model_local_clock(model, input->rx_us, &model->state_local_s);
    if (instance_changed) model->has_recent_completion = false;
    if (input->has_recent_completion && model->has_clock) {
        model->has_recent_completion = true;
        model->recent_local_s = input->recent_completion_s + model->tz_offset_s;
    }

    if (input->has_done_counter) {
        if (!model->has_done_baseline || instance_changed) {
            model->has_done_baseline = true;
            model->bridge_id = input->bridge_id;
            model->done_counter = input->done_counter;
        } else if (input->done_counter > model->done_counter) {
            model->done_counter = input->done_counter;
            if (previous == DS_FRESH) {
                events.ended = true;
                events.notice = DS_NOTICE_DONE;
            }
        }
    }
    if (previous != DS_FRESH || instance_changed || old_state != input->state) {
        if (input->state == DS_WAITING) events.notice = DS_NOTICE_WAITING;
        if (input->state == DS_ERROR) {
            events.failed = previous == DS_FRESH && !instance_changed;
            if (events.failed) events.notice = DS_NOTICE_ERROR;
        }
    }
    return events;
}

ds_notice_t dsh_model_apply(dsh_model_t *model, const ds_input_t *input)
{
    return dsh_model_ingest(model, input).notice;
}
