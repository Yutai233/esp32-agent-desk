#include "headset_model.h"

static void clear_audio(headset_model_t *model)
{
    model->status.audio_level = HEADSET_UNKNOWN_VALUE;
    model->status.music = false;
    model->hold_pending = false;
}

static void clear_readings(headset_model_t *model)
{
    model->status.battery_pct = HEADSET_UNKNOWN_VALUE;
    clear_audio(model);
}

void headset_model_init(headset_model_t *model)
{
    *model = (headset_model_t){0};
    clear_readings(model);
}

void headset_model_tick(headset_model_t *model, int64_t now_us)
{
    if (model->status.connection != HEADSET_UNKNOWN && now_us - model->conn_us > HEADSET_CONN_TTL_US) {
        model->status.connection = HEADSET_UNKNOWN;
        clear_readings(model);
    }
    if (model->status.battery_pct >= 0 && now_us - model->battery_us > HEADSET_BATTERY_TTL_US) {
        model->status.battery_pct = HEADSET_UNKNOWN_VALUE;
    }
    if (model->status.audio_level >= 0 && now_us - model->audio_us > HEADSET_AUDIO_TTL_US) {
        clear_audio(model);
    }
}

void headset_model_ingest(headset_model_t *model, const headset_update_t *update, int64_t rx_us)
{
    /* Age previous data before applying a new frame, even when both arrive
     * in the same UI tick after a stall. A late heartbeat cannot revive it. */
    headset_model_tick(model, rx_us);
    const int value = update->value;
    switch (update->kind) {
    case HEADSET_CONN:
        if (value < HEADSET_UNKNOWN || value > HEADSET_CONNECTED) return;
        if (value != HEADSET_CONNECTED || model->status.connection != HEADSET_CONNECTED) clear_readings(model);
        model->status.connection = (headset_connection_t)value;
        model->conn_us = rx_us;
        break;
    case HEADSET_BATTERY:
        if (model->status.connection != HEADSET_CONNECTED || value < HEADSET_UNKNOWN_VALUE ||
            value > HEADSET_MAX_BATTERY) return;
        model->status.battery_pct = (int8_t)value;
        model->battery_us = rx_us;
        break;
    case HEADSET_AUDIO:
        if (model->status.connection != HEADSET_CONNECTED || value < HEADSET_UNKNOWN_VALUE || value > HEADSET_MAX_AUDIO) return;
        if (value == HEADSET_UNKNOWN_VALUE) {
            clear_audio(model);
            return;
        }
        model->status.audio_level = (int8_t)value;
        model->audio_us = rx_us;
        /* A new sample must confirm the hold: a single unrefreshed sample
         * cannot start music merely by waiting for a UI timer. */
        if ((value >= 2) == model->status.music) {
            model->hold_pending = false;
        } else if (!model->hold_pending) {
            model->hold_pending = true;
            model->hold_since_us = rx_us;
        } else {
            const int64_t hold = model->status.music ? HEADSET_MUSIC_STOP_US : HEADSET_MUSIC_START_US;
            if (rx_us - model->hold_since_us >= hold) {
                model->status.music = !model->status.music;
                model->hold_pending = false;
            }
        }
        break;
    }
}
