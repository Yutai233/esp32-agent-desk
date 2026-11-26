#include "pc_model.h"

#define WARM_ENTER_C 65
#define WARM_EXIT_C 62
#define HOT_ENTER_C 75
#define HOT_EXIT_C 72

static bool fresh(int64_t now_us, int64_t sample_us)
{
    return sample_us >= 0 && now_us >= sample_us && now_us - sample_us <= PC_TTL_US;
}

static void reset_thermal(pc_model_t *model)
{
    model->thermal = PC_THERMAL_UNKNOWN;
    model->warm = model->hot = (pc_thermal_hold_t){0};
}

static void observe(pc_thermal_hold_t *hold, int temp, int enter, int exit, int64_t rx_us)
{
    const bool qualifies = hold->active ? temp <= exit : temp >= enter;
    if (qualifies && !hold->pending) hold->since_us = rx_us;
    hold->pending = qualifies;
}

static void commit(pc_thermal_hold_t *hold, int64_t now_us)
{
    if (hold->pending && now_us - hold->since_us >= PC_THERMAL_HOLD_US) {
        hold->active = !hold->active;
        hold->pending = false;
    }
}

void pc_model_ingest(pc_model_t *model, const pc_update_t *update, int64_t rx_us)
{
    for (unsigned i = 0; i < PC_METRIC_COUNT; ++i) {
        const uint8_t bit = PC_METRIC_BIT(i);
        if (!(update->fields & bit) || rx_us < model->last_us[i]) continue;
        /* A new reading cannot continue a hold across a gap in valid temperature data. */
        if (i == PC_TEMP && (!(update->valid & bit) || !fresh(rx_us, model->last_us[i]))) {
            reset_thermal(model);
        }
        model->last_us[i] = rx_us;
        if (update->valid & bit) {
            model->readings.value[i] = update->value[i];
            model->readings.valid |= bit;
            /* Check every arrival, even when several are drained in a single UI tick. */
            if (i == PC_TEMP) {
                observe(&model->warm, update->value[i], WARM_ENTER_C, WARM_EXIT_C, rx_us);
                observe(&model->hot, update->value[i], HOT_ENTER_C, HOT_EXIT_C, rx_us);
            }
        } else model->readings.valid &= (uint8_t)~bit;
    }
}

pc_readings_t pc_model_read(const pc_model_t *model, int64_t now_us)
{
    pc_readings_t readings = model->readings;
    for (unsigned i = 0; i < PC_METRIC_COUNT; ++i) {
        if (!fresh(now_us, model->last_us[i])) readings.valid &= (uint8_t)~PC_METRIC_BIT(i);
    }
    return readings;
}

bool pc_model_tick(pc_model_t *model, int64_t now_us)
{
    if (!(model->readings.valid & PC_METRIC_BIT(PC_TEMP)) || !fresh(now_us, model->last_us[PC_TEMP])) {
        reset_thermal(model);
        return false;
    }
    const bool was_hot = model->hot.active;
    commit(&model->warm, now_us);
    commit(&model->hot, now_us);
    model->thermal = model->hot.active ? PC_THERMAL_HOT : model->warm.active ? PC_THERMAL_WARM : PC_THERMAL_NORMAL;
    return !was_hot && model->hot.active;
}
