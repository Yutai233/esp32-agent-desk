#include "pc_history.h"

void pc_history_ingest(pc_history_t *history, const pc_update_t *update, int64_t rx_us)
{
    if (!update->fields || rx_us < history->last_rx_us) return;
    history->last_rx_us = rx_us;
    const uint32_t bucket = (uint32_t)(rx_us / PC_HISTORY_STEP_US);
    const unsigned index = bucket % PC_HISTORY_SLOTS;
    pc_history_sample_t *sample = &history->slots[index].sample;
    if (history->slots[index].tag != bucket + 1) {
        history->slots[index].tag = bucket + 1;
        *sample = (pc_history_sample_t){0};
        ++history->revision;
    }
    for (unsigned i = 0; i < PC_METRIC_COUNT; ++i) {
        const uint8_t bit = PC_METRIC_BIT(i);
        if (!(update->fields & bit)) continue;
        if (update->valid & bit) {
            if ((sample->readings.valid & bit) && sample->readings.value[i] == update->value[i]) continue;
            sample->readings.value[i] = update->value[i];
            sample->readings.valid |= bit;
        } else {
            if (sample->break_before & bit && !(sample->readings.valid & bit)) continue;
            /* Even if a valid reading later replaces this null in the same bucket,
             * it must not join the preceding bucket across the interruption. */
            sample->break_before |= bit;
            sample->readings.valid &= (uint8_t)~bit;
        }
        ++history->revision;
    }
}

pc_history_sample_t pc_history_read(const pc_history_t *history, int64_t bucket)
{
    if (bucket < 0) return (pc_history_sample_t){0};
    const unsigned index = (uint32_t)bucket % PC_HISTORY_SLOTS;
    if (history->slots[index].tag != (uint32_t)bucket + 1) return (pc_history_sample_t){0};
    return history->slots[index].sample;
}
