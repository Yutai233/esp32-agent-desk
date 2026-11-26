#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PC_TTL_US INT64_C(10000000)
#define PC_THERMAL_HOLD_US INT64_C(10000000)
#define PC_TEMP_MIN_C (-40)
#define PC_TEMP_MAX_C 150

/* PC_TEMP is the NVIDIA GPU temperature, never the legacy CPU reading. */
typedef enum { PC_TEMP, PC_CPU, PC_RAM, PC_METRIC_COUNT } pc_metric_t;
typedef enum { PC_THERMAL_UNKNOWN, PC_THERMAL_NORMAL, PC_THERMAL_WARM, PC_THERMAL_HOT } pc_thermal_t;

#define PC_METRIC_BIT(metric) (1u << (metric))

typedef struct {
    uint8_t fields; /* Absent field: leave its previous value and timestamp alone. */
    uint8_t valid;  /* Present but not valid: explicit null, clear immediately. */
    int16_t value[PC_METRIC_COUNT];
} pc_update_t;

typedef struct {
    uint8_t valid;
    int16_t value[PC_METRIC_COUNT];
} pc_readings_t;

typedef struct {
    bool active, pending;
    int64_t since_us;
} pc_thermal_hold_t;

typedef struct {
    pc_readings_t readings;
    int64_t last_us[PC_METRIC_COUNT];
    pc_thermal_t thermal;
    pc_thermal_hold_t warm, hot;
} pc_model_t;

void pc_model_ingest(pc_model_t *model, const pc_update_t *update, int64_t rx_us);
pc_readings_t pc_model_read(const pc_model_t *model, int64_t now_us);
/* Update the held temperature band; returns true only on entry to HOT. */
bool pc_model_tick(pc_model_t *model, int64_t now_us);
