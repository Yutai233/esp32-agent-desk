#pragma once

#include <stdbool.h>
#include <stdint.h>

#define HEADSET_CONN_TTL_US INT64_C(3000000)
#define HEADSET_BATTERY_TTL_US INT64_C(45000000)
#define HEADSET_AUDIO_TTL_US INT64_C(600000)
#define HEADSET_MUSIC_START_US INT64_C(300000)
#define HEADSET_MUSIC_STOP_US INT64_C(1500000)
#define HEADSET_UNKNOWN_VALUE (-1)
#define HEADSET_MAX_BATTERY 100
#define HEADSET_MAX_AUDIO 7

typedef enum { HEADSET_UNKNOWN, HEADSET_DISCONNECTED, HEADSET_CONNECTED } headset_connection_t;
typedef enum { HEADSET_CONN, HEADSET_BATTERY, HEADSET_AUDIO } headset_update_kind_t;

typedef struct {
    headset_update_kind_t kind;
    int8_t value; /* Connection enum or an integer reading; -1 explicitly clears a reading. */
} headset_update_t;

typedef struct {
    headset_connection_t connection;
    int8_t battery_pct, audio_level;
    bool music;
} headset_status_t;

typedef struct {
    headset_status_t status;
    int64_t conn_us, battery_us, audio_us, hold_since_us;
    bool hold_pending;
} headset_model_t;

void headset_model_init(headset_model_t *model);
void headset_model_ingest(headset_model_t *model, const headset_update_t *update, int64_t rx_us);
void headset_model_tick(headset_model_t *model, int64_t now_us);
