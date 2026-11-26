#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "pc_history.h"

int main(void)
{
    pc_history_t history = {0};
    const unsigned gpu = PC_METRIC_BIT(PC_TEMP);
    const unsigned cpu = PC_METRIC_BIT(PC_CPU);
    const unsigned ram = PC_METRIC_BIT(PC_RAM);
    const pc_update_t initial = {.fields = gpu | cpu, .valid = gpu | cpu, .value = {-5, 0}};
    const pc_update_t cpu_45 = {.fields = cpu, .valid = cpu, .value = {[PC_CPU] = 45}};
    const pc_update_t clear_cpu = {.fields = cpu};
    const pc_update_t ram_80 = {.fields = ram, .valid = ram, .value = {[PC_RAM] = 80}};

    assert(pc_history_read(&history, -1).readings.valid == 0);
    assert(pc_history_read(&history, 0).readings.valid == 0);
    pc_history_ingest(&history, &initial, 0);
    pc_history_sample_t point = pc_history_read(&history, 0);
    assert(point.readings.valid == (gpu | cpu));
    assert(point.readings.value[PC_TEMP] == -5 && point.readings.value[PC_CPU] == 0);
    pc_history_ingest(&history, &ram_80, PC_HISTORY_STEP_US - 1);
    point = pc_history_read(&history, 0);
    assert(point.readings.valid == (gpu | cpu | ram) && point.readings.value[PC_RAM] == 80);

    pc_history_ingest(&history, &cpu_45, PC_HISTORY_STEP_US);
    const uint32_t revision = history.revision;
    pc_history_ingest(&history, &cpu_45, PC_HISTORY_STEP_US + 1);
    assert(history.revision == revision);
    pc_history_ingest(&history, &clear_cpu, PC_HISTORY_STEP_US + 2);
    point = pc_history_read(&history, 1);
    assert(point.readings.valid == 0 && point.break_before == cpu);
    pc_history_ingest(&history, &cpu_45, PC_HISTORY_STEP_US + 3);
    pc_history_ingest(&history, &ram_80, PC_HISTORY_STEP_US + 2); /* Out of order. */
    point = pc_history_read(&history, 1);
    assert(point.readings.valid == cpu && point.break_before == cpu);
    assert(point.readings.value[PC_CPU] == 45);
    assert(!pc_history_read(&history, 2).readings.valid); /* No synthesized sample. */

    pc_history_ingest(&history, &ram_80, PC_HISTORY_SLOTS * PC_HISTORY_STEP_US);
    assert(pc_history_read(&history, 60).readings.valid == ram);
    assert(!pc_history_read(&history, 0).readings.valid); /* Overwritten once. */
    assert(pc_history_read(&history, 1).readings.valid == cpu);
    pc_history_ingest(&history, &cpu_45, 61 * PC_HISTORY_STEP_US);
    assert(!pc_history_read(&history, 1).readings.valid);
    assert(pc_history_read(&history, 61).break_before == 0);
    puts("PASS: PC history sparse time buckets, null/recovery, true zero and bounded storage");
    return 0;
}
