#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "pc_model.h"
#include "headset_model.h"
#include "git_push.h"
#include "firmware_release.h"
#include "air_quality.h"

#define DS_LABEL_CAPACITY 64
#define DSH_LINK_TTL_US INT64_C(10000000)
#define DSH_STATE_TTL_US INT64_C(15000000)

typedef enum {
    DS_FRAME_PING, DS_FRAME_STATE, DS_FRAME_PC, DS_FRAME_HEADSET, DS_FRAME_GIT_PUSH,
    DS_FRAME_APPROVAL, /* Live cue; consume out of band, not as DSH state. */
    DS_FRAME_FIRMWARE_BUILD, DS_FRAME_FIRMWARE_RELEASE, DS_FRAME_AIR_QUALITY,
} ds_frame_kind_t;
typedef enum { DS_IDLE, DS_WORKING, DS_WAITING, DS_ERROR, DS_DONE } ds_state_t;
typedef enum { DS_PHASE_UNKNOWN, DS_PHASE_THINKING, DS_PHASE_WORKING, DS_PHASE_COMPACTING } ds_phase_t;
typedef enum { DS_OFFLINE, DS_UNSYNCED, DS_STALE, DS_FRESH } ds_validity_t;
/* Numeric order is the on-screen priority. */
typedef enum { DS_NOTICE_NONE, DS_NOTICE_DONE, DS_NOTICE_ERROR, DS_NOTICE_WAITING } ds_notice_t;

#define DS_METRIC_MAX_TOKENS INT64_C(9007199254740991)
#define DS_METRIC_MAX_MINOR INT64_C(99999999999)
#define DS_TOKEN_HISTORY_DAYS 7
#define DS_BALANCE_HISTORY_MAX 16

typedef struct {
    bool has_tokens;
    uint8_t currency;  /* 0 = unavailable, 1 = CNY, 2 = USD */
    uint8_t token_history_mask;  /* Oldest day in bit 0; today in bit 6. */
    uint8_t balance_history_count;
    int64_t tokens;
    int64_t balance_minor;
    int64_t token_history[DS_TOKEN_HISTORY_DAYS];
    int64_t balance_history[DS_BALANCE_HISTORY_MAX];
} ds_metrics_t;

typedef struct {
    ds_frame_kind_t kind;
    int64_t rx_us;
    bool has_host_time;
    int64_t now_s;
    int32_t tz_offset_s;
    ds_state_t state;
    ds_phase_t phase;
    char label[DS_LABEL_CAPACITY];  /* UTF-8, supplied at a character boundary. */
    bool has_done_counter;
    uint32_t bridge_id;
    uint32_t done_counter;          /* Process lifetime count, not a daily count. */
    bool has_recent_completion;
    int64_t recent_completion_s;    /* Unix seconds from a reliable source. */
    ds_metrics_t metrics;
    pc_update_t pc;
    headset_update_t headset;
    union { /* Independent, mutually exclusive snapshots. */
        git_push_t git_push;
        firmware_build_t firmware_build;
        firmware_release_t firmware_release;
        air_quality_t air_quality;
    };
} ds_input_t;

typedef struct {
    bool online;
    bool synced;
    bool has_snapshot; /* Cached or live; not a link/synchronization flag. */
    int64_t last_link_us;
    int64_t last_state_us;
    ds_state_t state;
    ds_phase_t phase;
    char label[DS_LABEL_CAPACITY];
    bool has_done_baseline;
    uint32_t bridge_id;
    uint32_t done_counter;
    bool has_clock;
    bool clock_estimated; /* Restored without a running RTC; next valid host time clears it. */
    int64_t clock_epoch_s;
    int64_t clock_rx_us;
    int32_t tz_offset_s;
    bool has_state_time;
    int64_t state_local_s;
    bool has_recent_completion;
    int64_t recent_local_s;
    ds_metrics_t metrics;
} dsh_model_t;

#define DS_CACHE_SNAPSHOT 1u
#define DS_CACHE_CLOCK 2u
#define DS_CACHE_STATE_TIME 4u

/* NVS schema v1: only the latest displayable data, never session IDs,
 * counters, link state or arbitrary text. Changing the layout needs a new key. */
typedef struct {
    int64_t clock_epoch_s, state_local_s;
    int64_t tokens, balance_minor;
    int64_t token_history[DS_TOKEN_HISTORY_DAYS];
    int64_t balance_history[DS_BALANCE_HISTORY_MAX];
    int32_t tz_offset_s;
    uint8_t flags, state, phase, task, has_tokens, currency, token_mask, balance_count;
    uint8_t reserved[4];
} ds_cache_t;

typedef struct {
    ds_notice_t notice;
    bool accepted;
    bool status_changed; /* State or phase changed in an uninterrupted fresh stream. */
    bool ended;
    bool failed;       /* New failure from an uninterrupted fresh snapshot. */
    bool reset;        /* Expired stream or a different bridge instance. */
} ds_model_events_t;

void dsh_model_init(dsh_model_t *model);
void dsh_model_tick(dsh_model_t *model, int64_t now_us);
ds_model_events_t dsh_model_ingest(dsh_model_t *model, const ds_input_t *input);
ds_notice_t dsh_model_apply(dsh_model_t *model, const ds_input_t *input);
ds_validity_t dsh_model_validity(const dsh_model_t *model, int64_t now_us);
bool dsh_model_local_clock(const dsh_model_t *model, int64_t now_us, int64_t *local_s);
const char *dsh_model_task_label(const char *text);
void dsh_model_export_cache(const dsh_model_t *model, ds_cache_t *cache);
/* rtc_epoch_s = 0 if no clock survived reboot. A restored model is offline. */
bool dsh_model_restore_cache(dsh_model_t *model, const ds_cache_t *cache,
                             int64_t now_us, int64_t rtc_epoch_s);
