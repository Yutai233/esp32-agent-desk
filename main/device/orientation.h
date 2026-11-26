#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BUDDY_ORIENTATION_POLL_MS 50

typedef struct {
    int32_t filtered_x_mg;
    int32_t filtered_y_mg;
    uint32_t last_sample_ms;
    uint32_t candidate_since_ms;
    uint32_t last_supported_ms;
    uint16_t candidate_degrees;
    uint8_t candidate_samples;
    bool filter_valid;
} buddy_orientation_policy_t;

/* Reset after mode changes or an acquisition error. */
void buddy_orientation_policy_reset(buddy_orientation_policy_t *policy);
/* Pass a fresh sample in QMI8658 axes. True means this sample still supports a
 * stable direction; no angle is stored into degrees on false. The caller
 * owns the angle actually applied to display and touch. */
bool buddy_orientation_policy_sample(buddy_orientation_policy_t *policy,
                                     int32_t x_mg, int32_t y_mg, int32_t z_mg,
                                     uint32_t now_ms, uint16_t *degrees);

#ifdef ESP_PLATFORM

/* Call these from one serialized worker after the BSP I2C bus is initialized.
 * The first enabled poll probes and configures the sensor, with backoff on
 * failure. Disabling resets the policy and stops all subsequent polling. */
void buddy_orientation_set_enabled(bool enabled);
bool buddy_orientation_poll(uint32_t now_ms, uint16_t *stable_degrees);
#endif
