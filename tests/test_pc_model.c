#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "pc_model.h"

#define SEC(n) ((n) * INT64_C(1000000))
#define TEMP PC_METRIC_BIT(PC_TEMP)
#define CPU PC_METRIC_BIT(PC_CPU)
#define RAM PC_METRIC_BIT(PC_RAM)

static void temperature(pc_model_t *model, int temp, int64_t rx_us)
{
    const pc_update_t update = {.fields = TEMP, .valid = TEMP, .value = {[PC_TEMP] = temp}};
    pc_model_ingest(model, &update, rx_us);
}

static void test_readings(void)
{
    pc_model_t model = {0};
    assert(!pc_model_read(&model, 0).valid);
    const pc_update_t usage = {.fields = CPU | RAM, .valid = CPU | RAM,
        .value = {[PC_CPU] = 0, [PC_RAM] = 100}};
    pc_model_ingest(&model, &usage, 0);
    temperature(&model, -40, SEC(2));
    pc_readings_t reading = pc_model_read(&model, SEC(10));
    assert(reading.valid == (CPU | RAM | TEMP));
    assert(reading.value[PC_CPU] == 0 && reading.value[PC_RAM] == 100 && reading.value[PC_TEMP] == -40);
    assert(pc_model_read(&model, SEC(10) + 1).valid == TEMP);
    pc_model_ingest(&model, &(pc_update_t){.fields = TEMP}, SEC(11));
    assert(!pc_model_read(&model, SEC(11)).valid);
    temperature(&model, 72, SEC(9)); /* An older queued reading cannot undo a clear. */
    assert(!pc_model_read(&model, SEC(11)).valid);
}

static void test_thermal_holds(void)
{
    pc_model_t model = {0};
    temperature(&model, 65, 0);
    temperature(&model, 75, SEC(4));
    temperature(&model, 76, SEC(8));
    assert(!pc_model_tick(&model, SEC(10) - 1) && model.thermal == PC_THERMAL_NORMAL);
    assert(!pc_model_tick(&model, SEC(10)) && model.thermal == PC_THERMAL_WARM);
    assert(pc_model_tick(&model, SEC(14)) && model.thermal == PC_THERMAL_HOT);
    assert(!pc_model_tick(&model, SEC(14) + 1));
    /* Readings in the deadband do not send the whale back and forth between bands. */
    temperature(&model, 74, SEC(16));
    temperature(&model, 74, SEC(23));
    assert(!pc_model_tick(&model, SEC(26)) && model.thermal == PC_THERMAL_HOT);
    temperature(&model, 72, SEC(27));
    temperature(&model, 72, SEC(33));
    assert(!pc_model_tick(&model, SEC(37)) && model.thermal == PC_THERMAL_WARM);
    temperature(&model, 63, SEC(38));
    temperature(&model, 63, SEC(44));
    assert(!pc_model_tick(&model, SEC(48)) && model.thermal == PC_THERMAL_WARM);
    temperature(&model, 62, SEC(49));
    temperature(&model, 62, SEC(55));
    assert(!pc_model_tick(&model, SEC(59)) && model.thermal == PC_THERMAL_NORMAL);
    temperature(&model, 75, SEC(60));
    temperature(&model, 75, SEC(66));
    assert(pc_model_tick(&model, SEC(70)) && model.thermal == PC_THERMAL_HOT);
    assert(!pc_model_tick(&model, SEC(76) + 1) && model.thermal == PC_THERMAL_UNKNOWN);
}

static void test_interrupted_holds(void)
{
    pc_model_t model = {0};
    temperature(&model, 78, 0);
    temperature(&model, 76, SEC(5));
    temperature(&model, 74, SEC(9));
    temperature(&model, 78, SEC(9)); /* Both arrivals can share a UI tick. */
    assert(!pc_model_tick(&model, SEC(10)) && model.thermal == PC_THERMAL_WARM);
    pc_model_ingest(&model, &(pc_update_t){.fields = TEMP}, SEC(15));
    assert(!pc_model_tick(&model, SEC(15)) && model.thermal == PC_THERMAL_UNKNOWN);
    temperature(&model, 80, SEC(15));
    temperature(&model, 80, SEC(26)); /* The gap must reset the hold, even without a tick. */
    assert(!pc_model_tick(&model, SEC(26)) && model.thermal == PC_THERMAL_NORMAL);
    temperature(&model, 80, SEC(32));
    assert(pc_model_tick(&model, SEC(36)) && model.thermal == PC_THERMAL_HOT);
}

int main(void)
{
    test_readings();
    test_thermal_holds();
    test_interrupted_holds();
    puts("PC telemetry model tests passed");
    return 0;
}
