#include "mock_source.h"

#include <stddef.h>
#include <string.h>

#define SECOND_US INT64_C(1000000)
#define DEMO_EPOCH_S INT64_C(1795268700)
#define DEMO_TZ_S (8 * 3600)

static const struct {
    int second;
    ds_frame_kind_t kind;
    ds_state_t state;
    const char *label;
} steps[] = {
    {0,  DS_FRAME_PING,  DS_IDLE,    NULL},
    {2,  DS_FRAME_STATE, DS_IDLE,    NULL},
    {4,  DS_FRAME_STATE, DS_WORKING, "运行测试"},
    {6,  DS_FRAME_STATE, DS_WAITING, "核对触摸映射"},
    {8,  DS_FRAME_STATE, DS_WAITING, "核对触摸映射"},
    {10, DS_FRAME_STATE, DS_WORKING, "运行测试"},
    {12, DS_FRAME_STATE, DS_DONE,    NULL},
    {14, DS_FRAME_STATE, DS_DONE,    NULL},
    {16, DS_FRAME_STATE, DS_ERROR,   "运行测试"},
    {18, DS_FRAME_PING,  DS_IDLE,    NULL},
    {20, DS_FRAME_PING,  DS_IDLE,    NULL},
    {22, DS_FRAME_PING,  DS_IDLE,    NULL},
    {24, DS_FRAME_PING,  DS_IDLE,    NULL},
    {26, DS_FRAME_PING,  DS_IDLE,    NULL},
    {28, DS_FRAME_PING,  DS_IDLE,    NULL},
    {30, DS_FRAME_PING,  DS_IDLE,    NULL},
    {32, DS_FRAME_PING,  DS_IDLE,    NULL},
    {34, DS_FRAME_PING,  DS_IDLE,    NULL},
    {36, DS_FRAME_PING,  DS_IDLE,    NULL},
    {38, DS_FRAME_PING,  DS_IDLE,    NULL},
};

void mock_source_init(mock_source_t *source, int64_t now_us)
{
    *source = (mock_source_t){.started_us = now_us};
}

bool mock_source_poll(mock_source_t *source, int64_t now_us, ds_input_t *input)
{
    const int64_t current_cycle = (now_us - source->started_us) / MOCK_CYCLE_US;
    /* If a caller was suspended for a full cycle, don't replay old animation. */
    if (current_cycle > source->cycle) {
        source->cycle = current_cycle;
        source->step = 0;
    }
    if (source->step >= sizeof(steps) / sizeof(*steps)) return false;

    const unsigned step = source->step;
    const int64_t cycle_us = source->cycle * MOCK_CYCLE_US;
    const int64_t due_us = source->started_us + cycle_us + steps[step].second * SECOND_US;
    if (now_us < due_us) return false;
    ++source->step;

    *input = (ds_input_t){
        .kind = steps[step].kind,
        .rx_us = due_us,
        .has_host_time = steps[step].second != 0,
        .now_s = DEMO_EPOCH_S + cycle_us / SECOND_US + steps[step].second,
        .tz_offset_s = DEMO_TZ_S,
        .state = steps[step].state,
        .phase = steps[step].second == 4 ? DS_PHASE_THINKING :
                 steps[step].second == 10 ? DS_PHASE_WORKING : DS_PHASE_UNKNOWN,
        .has_done_counter = steps[step].kind == DS_FRAME_STATE,
        .bridge_id = 1,
        .done_counter = 12u + (uint32_t)source->cycle + (steps[step].second >= 12),
        .has_recent_completion = steps[step].state == DS_DONE,
        .recent_completion_s = DEMO_EPOCH_S + cycle_us / SECOND_US + 12,
    };
    if (steps[step].label) strcpy(input->label, steps[step].label);
    return true;
}
